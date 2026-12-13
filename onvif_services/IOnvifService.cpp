#include "../utility/MetadataConfiguration.h"
#include "../utility/RequestAuthentication.h"
#include "IOnvifService.h"

#include "../Logger.h"

#include "../Server.h"
#include "../HttpServer.h"
#include "../include/IOnvifServer.h"

#include "onvif_services/service_configs.h"

#include "device_service.h"

#include "../utility/HttpHelper.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/SoapHelper.h"
#include "../utility/XmlParser.h"

#include "../onvif/OnvifRequest.h"

#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

#include <exception>
#include <sstream>

namespace pt = boost::property_tree;

namespace osrv
{
namespace
{
void WriteProfileFault(HttpServer::Response& response, const std::map<std::string, std::string>& ns,
		const char* reason, const char* subcode, const char* detail, bool receiver = false)
{
	auto envelope = utility::soap::getEnvelopeTree(ns);
	auto& fault = envelope.add_child("s:Body.s:Fault", {});
	fault.put("s:Code.s:Value", receiver ? "s:Receiver" : "s:Sender");
	fault.put("s:Code.s:Subcode.s:Value", subcode);
	if (*detail)
		fault.put("s:Code.s:Subcode.s:Subcode.s:Value", detail);
	fault.put("s:Reason.s:Text", reason);
	fault.put("s:Reason.s:Text.<xmlattr>.xml:lang", "en");
	pt::ptree document;
	document.add_child("s:Envelope", envelope);
	std::ostringstream xml;
	pt::write_xml(xml, document);
	utility::http::fillResponseWithHeaders(response, xml.str(),
			receiver ? utility::http::ServerErrorDefaultWriter : utility::http::ClientErrorDefaultWriter);
}
}

struct RequestHandler
{
public:
	RequestHandler(std::shared_ptr<IOnvifService> service, std::shared_ptr<ILogger> log,
								 const std::map<std::string, std::string>& xml_ns)
			: service_(service), log_(log), xml_ns_(xml_ns)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request)
	{
		const bool recordingRoute = service_->ServiceName() == "recording_control" ||
			service_->ServiceName() == "receiver";
		std::string method;
		exns::Parser tree;
		try
		{
			std::istringstream is(request->content.string());
			pt::xml_parser::read_xml(is, static_cast<pt::ptree&>(tree), pt::xml_parser::no_comments);
			method = tree.___getMethod();
		}
		catch (const pt::xml_parser_error& e)
		{
			log_->Error(e.what());
		}

		auto handlers = service_->Handlers();
		auto handler_it =
				std::ranges::find_if(handlers, [&method](const HandlerSP handler) { return handler->name() == method; });
		const bool videoSourceUpdate = service_->ServiceName() == "media" && method == "SetVideoSourceConfiguration";

		std::shared_ptr<ServerConfigs> srv_cfg = service_->OnvifServer()->GetServerConfigs();
		if (handler_it != handlers.end())
		{
			// check user credentials
			try
			{
				auto handler_ptr = *handler_it;
				log_->Debug("Handling " + service_->ServiceName() + " request: " + handler_ptr->name());

				auto current_user = utility::auth::Authenticate(*srv_cfg, *request, tree, handler_ptr->security_level());

				srv_cfg->journal->Client("ONVIF", request->remote_endpoint().address().to_string(),
					current_user == osrv::auth::USER_TYPE::ADMIN ? "administrator" :
					current_user == osrv::auth::USER_TYPE::OPERATOR ? "operator" :
					current_user == osrv::auth::USER_TYPE::USER ? "user" : "unauthenticated");
				const auto catalogLock = service_->OnvifServer()->MediaProfilesManager()->Lock();
				(*handler_ptr)(response, request);
			}
			catch (const utility::auth::Rejected& e)
			{
				srv_cfg->journal->Add("warn", "client", "ONVIF",
						"Authentication or access check rejected a request from " +
						request->remote_endpoint().address().to_string());
				log_->Error(e.what());

				utility::auth::Reject(*response, *srv_cfg, e);
			}
			catch (const metadata::Fault& error)
			{
				auto ns = xml_ns_;
				ns["ter"] = "http://www.onvif.org/ver10/error";
				auto envelope = utility::soap::getEnvelopeTree(ns);
				envelope.put("s:Body.s:Fault.s:Code.s:Value", "s:Sender");
				envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", "ter:InvalidArgVal");
				envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Subcode.s:Value", "ter:" + error.detail);
				envelope.put("s:Body.s:Fault.s:Reason.s:Text", error.what());
				envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
				pt::ptree document;
				document.add_child("s:Envelope", envelope);
				std::ostringstream out;
				pt::write_xml(out, document);
				utility::http::fillResponseWithHeaders(*response, out.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::well_formed& e) {
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:WellFormed");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", e.what());
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::no_such_profile&)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:InvalidArgVal");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:NoProfile");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", "Profile Not Exist");
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::profile_exists& e)
			{
				WriteProfileFault(*response, xml_ns_, e.what(), "ter:InvalidArgVal", "ter:ProfileExists");
			}
			catch (const osrv::profile_capacity_reached& e)
			{
				WriteProfileFault(*response, xml_ns_, e.what(), "ter:Action", "ter:MaxNVTProfiles", true);
			}
			catch (const osrv::deletion_of_fixed_profile& e)
			{
				WriteProfileFault(*response, xml_ns_, e.what(), "ter:Action", "ter:DeletionOfFixedProfile");
			}
			catch (const osrv::invalid_token& e)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:InvalidArgVal");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:NoConfig");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", "Config Not Exist");
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::incomplete_configuration& e)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Receiver");
				code_node.add("s:Subcode.s:Value", "ter:Action");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:IncompleteConfiguration");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text",
													"The specified media profile does contain either unused sources or encoder configurations "
													"without a corresponding source.");
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::no_entity&)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:InvalidArgVal");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:NoEntity");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", "No such PTZ Node on the device");
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::no_config& e)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:InvalidArgVal");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:NoConfig");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", e.what());
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::invalid_module& e)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:InvalidArgVal");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:InvalidModule");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", e.what());
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::name_already_existent& e)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Sender");
				code_node.add("s:Subcode.s:Value", "ter:InvalidArgVal");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:NameAlreadyExistent");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", e.what());
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::too_many_modules& e)
			{
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Receiver");
				code_node.add("s:Subcode.s:Value", "ter:Action");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:TooManyModules");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", e.what());
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const osrv::configuration_conflict& e)
			{
				if (videoSourceUpdate)
				{
					WriteProfileFault(*response, xml_ns_, "The video source configuration conflicts with another update",
							"ter:Action", "ter:ConfigurationConflict", true);
					return;
				}
				auto envelope_tree = utility::soap::getEnvelopeTree(xml_ns_);

				boost::property_tree::ptree code_node;
				code_node.add("s:Value", "s:Receiver");
				code_node.add("s:Subcode.s:Value", "ter:Action");
				code_node.add("s:Subcode.s:Subcode.s:Value", "ter:ConfigurationConflict");
				envelope_tree.add_child("s:Body.s:Fault.s:Code", code_node);
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text", e.what());
				envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");

				pt::ptree root_tree;
				root_tree.put_child("s:Envelope", envelope_tree);

				std::ostringstream os;
				pt::write_xml(os, root_tree);

				utility::http::fillResponseWithHeaders(*response, os.str(), utility::http::ClientErrorDefaultWriter);
			}
			catch (const std::exception& e)
			{
				std::ostringstream oss;
				oss << "A server's error occured in " << service_->ServiceName() << " while processing: " << method
						<< ". Info: " << e.what();
				log_->Error(oss.str());
				srv_cfg->journal->Add("error", "system", "ONVIF", "SOAP request processing failed; see process log");

				if (recordingRoute || videoSourceUpdate)
					WriteProfileFault(*response, xml_ns_, "The operation could not be completed", "ter:Action", "", true);
				else
					*response << "HTTP/1.1 500 Server error\r\nContent-Length: " << 0 << "\r\n\r\n";
			}
		}
		else
		{
			std::ostringstream oss;
			oss << "Not found an appropriate handler in " << service_->ServiceName() << " for: " << method;
			log_->Error(oss.str());
			if (recordingRoute)
			{
				if (method.empty())
					WriteProfileFault(*response, xml_ns_, "Invalid SOAP request", "ter:TagMismatch", "");
				else
					WriteProfileFault(*response, xml_ns_, "The requested operation is unavailable",
									  "ter:ActionNotSupported", "ter:NotImplemented", true);
			}
			else
				*response << "HTTP/1.1 400 Bad request\r\nContent-Length: " << 0 << "\r\n\r\n";
		}
	}

private:
	std::shared_ptr<IOnvifService> service_;
	std::shared_ptr<ILogger> log_;
	const std::map<std::string, std::string>& xml_ns_;
};
} // namespace osrv

osrv::IOnvifService::IOnvifService(const std::string& service_uri, const std::string& service_name,
																	 std::shared_ptr<IOnvifServer> srv)
		: service_uri_(service_uri),
			service_name_(service_name), configs_ptree_{ServiceConfigs(service_name, srv->ConfigsPath())}, onvif_server_(srv),
			http_server_(srv->GetHttpServer()), server_configs_(srv->GetServerConfigs()), log_(srv->Logger())
{
}

void osrv::IOnvifService::Run()
{
	if (is_running_)
		return;

	const auto dvc_srv_cfg = onvif_server_->DeviceService()->configs_ptree_;
	for (auto namespaces_tree = configs_ptree_->get_child("Namespaces"); const auto& [key, tree] : namespaces_tree)
		xml_namespaces_.try_emplace(key, tree.get_value<std::string>());

	xml_namespaces_.try_emplace("ter", "http://www.onvif.org/ver10/error");
	xml_namespaces_.try_emplace("osrv", "urn:onvif-server-emulator:analytics");
	if (service_name_ == "media" || service_name_ == "media2") xml_namespaces_.try_emplace("wsnt", "http://docs.oasis-open.org/wsn/b-2");

	const auto service_config = dvc_srv_cfg->find("GetServices");
	auto search_configs =
			std::ranges::find_if(service_config->second, [uri = service_uri_](const pt::ptree::iterator::value_type& tree) {
				return tree.second.get<std::string>("namespace") == uri;
			});
	if (service_name_ == "recording_control" || service_name_ == "receiver")
		if (search_configs == service_config->second.end() || !search_configs->second.get<bool>("Enabled", true))
			return;

	std::string search_xaddr = "/" + search_configs->second.get<std::string>("XAddr");

	log_->Info("Running " + service_name_ + " service on address: " + search_xaddr);

	http_server_->resource[search_xaddr]["POST"] = [this](std::shared_ptr<HttpServer::Response> response,
																												std::shared_ptr<HttpServer::Request> request) {
		RequestHandler(shared_from_this(), log_, xml_namespaces_)(response, request);
	};

	is_running_ = true;
}
