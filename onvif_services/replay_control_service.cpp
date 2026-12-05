#include "replay_control_service.h"
#include "../onvif/Recording.h"
#include "../utility/MetadataConfiguration.h"
#include "../utility/StreamTransport.h"
#include "../utility/XmlParser.h"
#include <algorithm>
#include <set>

#include "../onvif/OnvifRequest.h"

#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"

// TODO: it was included only for made ServerConfigs declaration
// move ServerConfigs to a separate file
#include "../Server.h"

#include <boost/property_tree/xml_parser.hpp>

// the list of implemented methods
const std::string GetReplayUri{"GetReplayUri"};

namespace pt = boost::property_tree;

namespace osrv
{
pt::ptree ReplayCapabilities()
{
	pt::ptree capabilities;
	capabilities.put("<xmlattr>.ReversePlayback", "false");
	capabilities.put("<xmlattr>.RTP_RTSP_TCP", "true");
	return capabilities;
}

namespace
{
constexpr auto SoapNamespace = "http://www.w3.org/2003/05/soap-envelope";

bool Matches(const pt::ptree::value_type& element, std::string_view local, std::string_view uri,
						 std::initializer_list<const pt::ptree*> scope)
{
	if (exns::get_element_without_ns(element.first) != local)
		return false;
	const auto colon = element.first.find(':');
	auto declaration = std::string("<xmlattr>/xmlns");
	if (colon != std::string::npos)
		declaration += ":" + element.first.substr(0, colon);
	const pt::ptree::path_type path(declaration, '/');
	for (const auto* node : scope)
		if (const auto value = node->get_optional<std::string>(path))
			return *value == uri;
	return false;
}

bool HasArguments(const pt::ptree& operation)
{
	if (operation.data().find_first_not_of(" \t\r\n") != std::string::npos)
		return true;
	return std::ranges::any_of(operation, [](const auto& child) {
		return child.first != "<xmlattr>" || std::ranges::any_of(child.second, [](const auto& attribute) {
			return attribute.first != "xmlns" && !attribute.first.starts_with("xmlns:");
		});
	});
}

struct GetReplayCapabilitiesHandler : OnvifRequestBase
{
	GetReplayCapabilitiesHandler(const std::map<std::string, std::string>& ns, const std::shared_ptr<pt::ptree>& configs)
			: OnvifRequestBase("GetServiceCapabilities", auth::SECURITY_LEVELS::PRE_AUTH, ns, configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree document;
		std::istringstream input(request->content.string());
		pt::read_xml(input, document, pt::xml_parser::no_comments);

		const auto& envelope = document.front();
		const auto body = exns::find("Body", envelope.second);
		auto fault = !Matches(envelope, "Envelope", SoapNamespace, {&envelope.second}) || body == envelope.second.not_found()
										 ? "ter:TagMismatch" : nullptr;
		if (!fault)
		{
			const auto operations = exns::find_hierarchy_elements("GetServiceCapabilities", body->second);
			if (!Matches(*body, "Body", SoapNamespace, {&body->second, &envelope.second}) || operations.empty() ||
					!Matches(*operations.front(), name(), SERVICE_URI::REPLAY,
									 {&operations.front()->second, &body->second, &envelope.second}))
				fault = "ter:TagMismatch";
			else if (body->second.size() - body->second.count("<xmlattr>") != 1 || HasArguments(operations.front()->second))
				fault = "ter:InvalidArgs";
		}

		auto namespaces = ns_;
		namespaces["s"] = SoapNamespace;
		namespaces["trp"] = SERVICE_URI::REPLAY;
		auto envelope_tree = utility::soap::getEnvelopeTree(namespaces);
		if (fault)
		{
			envelope_tree.put("s:Body.s:Fault.s:Code.s:Value", "s:Sender");
			envelope_tree.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", fault);
			envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text",
												std::string_view(fault) == "ter:TagMismatch" ? "Tag Mismatch" : "Invalid Args");
			envelope_tree.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		}
		else
			envelope_tree.add_child("s:Body.trp:GetServiceCapabilitiesResponse.trp:Capabilities", ReplayCapabilities());

		pt::ptree root;
		root.add_child("s:Envelope", envelope_tree);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(),
				fault ? utility::http::ClientErrorDefaultWriter : utility::http::NoErrorDefaultWriter);
	}
};
} // namespace

struct GetReplayHandler : public OnvifRequestBase
{
	GetReplayHandler(const std::map<std::string, std::string>& ns, const std::shared_ptr<osrv::ServerConfigs> srv_configs,
									 const std::shared_ptr<pt::ptree>& configs, const std::string& configs_path)
			: OnvifRequestBase(GetReplayUri, auth::SECURITY_LEVELS::READ_MEDIA, ns, configs), srv_configs_(srv_configs)
	{
		if (!srv_configs_->archive)
			for (const auto& recording : RecordingsReaderFromConfig(configs_path + "/recording_search.config").Recordings())
				recordings_.insert(recording->Token());
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree document;
		std::istringstream input(request->content.string());
		pt::read_xml(input, document);
		const auto& operation = StreamOperation(document, "GetReplayUri");
		auto recording = exns::find_hierarchy("Envelope.Body.GetReplayUri.RecordingToken", document);
		const auto base = StreamAddress(*srv_configs_, operation, false, HttpServer::IsSecure(request));
		std::string uri;
		if (srv_configs_->archive)
		{
			if (!srv_configs_->archive->Recording(recording))
				throw metadata::Fault("NoRecording", "The recording does not exist");
			srv_configs_->prepare_replay(recording);
			uri = base + "onvif/replay/" + recording;
		}
		else
		{
			if (!recordings_.contains(recording))
				throw metadata::Fault("NoRecording", "The recording does not exist");
			uri = base + "Recording0";
		}

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add("s:Body.trp:GetReplayUriResponse.trp:Uri", uri);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const std::shared_ptr<osrv::ServerConfigs> srv_configs_;
	std::set<std::string> recordings_;
};

ReplayControlService::ReplayControlService(const std::string& service_uri, const std::string& service_name,
																					 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)

{
	requestHandlers_.push_back(std::make_shared<GetReplayCapabilitiesHandler>(xml_namespaces_, configs_ptree_));
	requestHandlers_.push_back(std::make_shared<GetReplayHandler>(
			xml_namespaces_, srv->GetServerConfigs(), configs_ptree_, srv->ConfigsPath()));
}
} // namespace osrv
