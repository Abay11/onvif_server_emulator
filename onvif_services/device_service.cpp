#include "media2_service.h"
#include "device_service.h"
#include "receiver_service.h"
#include "ptz_service.h"
#include "../utility/ChannelTopology.h"
#include "../utility/MediaProfilesManager.h"
#include "analytics_service.h"
#include "deviceio_service.h"
#include "recording_search_service.h"
#include "replay_control_service.h"

#include "../onvif/OnvifRequest.h"

#include "../Logger.h"
#include "../Server.h"
#include "../utility/ApplicationReboot.h"
#include "../utility/HttpDigestHelper.h"
#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"
#include "../utility/XmlParser.h"

#include "../HttpServer.h"

#include <algorithm>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

// List of implemented methods
const std::string GetCapabilities = "GetCapabilities";
const std::string GetDeviceInformation = "GetDeviceInformation";
const std::string GetNetworkInterfaces = "GetNetworkInterfaces";
const std::string GetRelayOutputs = "GetRelayOutputs";
const std::string GetServices = "GetServices";
const std::string GetScopes = "GetScopes";
const std::string GetSystemDateAndTime = "GetSystemDateAndTime";

namespace pt = boost::property_tree;

namespace osrv
{
namespace
{
pt::ptree AuthenticationCapabilities(const ServerConfigs& config)
{
	pt::ptree result, network, security, system;
	const bool digest = config.auth_scheme_ == AUTH_SCHEME::DIGEST || config.auth_scheme_ == AUTH_SCHEME::DIGEST_WSS;
	const bool wss = config.auth_scheme_ == AUTH_SCHEME::WSS || config.auth_scheme_ == AUTH_SCHEME::DIGEST_WSS;
	security.put(pt::ptree::path_type("<xmlattr>/TLS1.0", '/'), "false");
	security.put(pt::ptree::path_type("<xmlattr>/TLS1.1", '/'), "false");
	security.put(pt::ptree::path_type("<xmlattr>/TLS1.2", '/'), config.https_enabled_ ? "true" : "false");
	security.put("<xmlattr>.HttpDigest", digest ? "true" : "false");
	security.put("<xmlattr>.UsernameToken", wss ? "true" : "false");
	if (digest) security.put("<xmlattr>.HashingAlgorithms", "MD5 SHA-256 SHA-512-256");
	result.add_child("tds:Network", network);
	result.add_child("tds:Security", security);
	result.add_child("tds:System", system);
	return result;
}
}
struct GetServiceCapabilitiesHandler : public OnvifRequestBase
{
	GetServiceCapabilitiesHandler(const std::map<std::string, std::string>& xs,
		const std::shared_ptr<pt::ptree>& configs, const std::shared_ptr<ServerConfigs>& config)
		: OnvifRequestBase("GetServiceCapabilities", auth::SECURITY_LEVELS::PRE_AUTH, xs, configs), config_(config) {}
	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request>) override
	{
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		envelope.add_child("s:Body.tds:GetServiceCapabilitiesResponse.tds:Capabilities", AuthenticationCapabilities(*config_));
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str());
	}
	std::shared_ptr<ServerConfigs> config_;
};

struct GetCapabilitiesHandler : public OnvifRequestBase
{
	GetCapabilitiesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
												 osrv::ServerConfigs& server_cfg, const std::string& server_address,
												 const utility::media::MediaProfilesManager& manager)
			: OnvifRequestBase(GetCapabilities, auth::SECURITY_LEVELS::PRE_AUTH, xs, configs), srv_cfgs_(server_cfg),
				srv_addr_(server_address), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		// this processor will add a full network address to service's paths from configs
		struct XAddrProcessor
		{
			XAddrProcessor(const std::string& addr) : address_(addr)
			{
			}

			void operator()(const std::string& element, std::string& elData)
			{
				if (element == "XAddr")
				{
					elData = address_ + elData;
				}
			}

			const std::string address_;
		};

		auto capabilities_config = service_configs_->get_child("GetCapabilities");
		if (auto analyticsCapabilities = capabilities_config.get_child_optional("Analytics"))
			analyticsCapabilities->put("AnalyticsModuleSupport", analytics::ModuleSupport);
		capabilities_config.put("Extension.DeviceIO.AudioOutputs", manager_.AudioOutputs().size());
		if (const auto* topology = manager_.Topology())
		{
			capabilities_config.put("Extension.DeviceIO.VideoSources", topology->Channels().size());
			capabilities_config.put("Extension.DeviceIO.AudioSources",
															manager_.ReaderWriter()->ConfigsTree().get_child("AudioSources").size());
		}
		if (srv_cfgs_.archive)
		{
			capabilities_config.erase("Search");
			const auto& services = service_configs_->get_child(GetServices);
			const auto recordingService = std::ranges::find_if(services, [](const auto& pair) {
				return pair.second.template get<std::string>("namespace") == SERVICE_URI::RECORDING &&
					pair.second.template get<bool>("Enabled", true);
			});
			if (recordingService != services.end())
			{
				capabilities_config.put("Extension.Recording.XAddr", recordingService->second.get<std::string>("XAddr"));
				capabilities_config.put("Extension.Recording.ReceiverSource", srv_cfgs_.receiver_enabled);
				capabilities_config.put("Extension.Recording.MediaProfileSource", true);
				const auto& recording = srv_cfgs_.recording_capabilities;
				capabilities_config.put("Extension.Recording.DynamicRecordings",
					recording && recording->get<bool>("<xmlattr>.DynamicRecordings"));
				capabilities_config.put("Extension.Recording.DynamicTracks",
					recording && recording->get<bool>("<xmlattr>.DynamicTracks"));
				capabilities_config.put("Extension.Recording.MaxStringLength", 256);
			}
			capabilities_config.put("Extension.Search.XAddr", "onvif/search_service");
			capabilities_config.put("Extension.Search.MetadataSearch", false);
			capabilities_config.put("Extension.Replay.XAddr", "onvif/replay_service");
			if (srv_cfgs_.receiver_enabled)
				for (const auto& [_, service] : services)
					if (service.get<std::string>("namespace") == SERVICE_URI::RECEIVER &&
						service.get<bool>("Enabled", true))
					{
						pt::ptree receiver;
						receiver.put("XAddr", service.get<std::string>("XAddr"));
						const auto caps = ReceiverCapabilities();
						for (const auto& [attribute, value] : caps.get_child("<xmlattr>"))
							receiver.put(attribute, value.data());
						capabilities_config.put_child("Extension.Receiver", receiver);
						break;
					}
		}

		pt::ptree capabilities_node;
		utility::soap::jsonNodeToXml(capabilities_config, capabilities_node, "tt", XAddrProcessor(srv_addr_));

		// here cound of DI is overrided dynamically depending on the actually count of DI in the config file
		const auto inputs = std::to_string(srv_cfgs_.digital_inputs_.size());
		if (auto io = capabilities_node.get_child_optional("tt:Device.tt:IO"))
		{
			io->erase("tt:InputConnectors");
			io->push_front({"tt:InputConnectors", pt::ptree(inputs)});
		}
		else
			capabilities_node.put("tt:Device.tt:IO.tt:InputConnectors", inputs);

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add_child("s:Body.tds:GetCapabilitiesResponse.tds:Capabilities", capabilities_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	osrv::ServerConfigs& srv_cfgs_;
	const std::string srv_addr_;
	const utility::media::MediaProfilesManager& manager_;
};

struct GetDeviceInformationHandler : public OnvifRequestBase
{
	GetDeviceInformationHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs)
			: OnvifRequestBase(GetDeviceInformation, auth::SECURITY_LEVELS::READ_SYSTEM, xs, configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		auto device_info_config = service_configs_->get_child("GetDeviceInformation");
		pt::ptree device_info_node;

		utility::soap::jsonNodeToXml(device_info_config, device_info_node, "tds");

		envelope_tree.add_child("s:Body.tds:GetDeviceInformationResponse", device_info_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

struct GetNetworkInterfacesHandler : public OnvifRequestBase
{
	GetNetworkInterfacesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs)
			: OnvifRequestBase(GetNetworkInterfaces, auth::SECURITY_LEVELS::READ_SYSTEM, xs, configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		auto network_interfaces_config = service_configs_->get_child("GetNetworkInterfaces");
		pt::ptree network_interfaces_node;

		// this processor will add a xml ns depending on element
		struct NsProcessor
		{
			void operator()(std::string& element, std::string& elData)
			{
				if (element == "NetworkInterfaces")
				{
					// currently implemented only Loopback address
					element = "tds:" + element;
				}
				else
				{
					element = "tt:" + element;
				}
			}
		};

		utility::soap::jsonNodeToXml(network_interfaces_config, network_interfaces_node, "", NsProcessor());

		envelope_tree.add_child("s:Body.tds:GetNetworkInterfacesResponse", network_interfaces_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

struct GetRelayOutputsHandler : public OnvifRequestBase
{
	GetRelayOutputsHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs)
			: OnvifRequestBase(GetRelayOutputs, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		// TODO: here is just stub response
		envelope_tree.add("s:Body.tds:GetRelayOutputsResponse", "");

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

struct GetServicesHandler : public OnvifRequestBase
{
	GetServicesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
										 const std::shared_ptr<IOnvifServer>& srv)
			: OnvifRequestBase(GetServices, auth::SECURITY_LEVELS::PRE_AUTH, xs, configs),
				server_config_(srv->GetServerConfigs()), server_(*srv)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree xml_tree;
		auto request_str = request->content.string();
		std::istringstream is(request_str);
		pt::xml_parser::read_xml(is, xml_tree, pt::xml_parser::trim_whitespace);

		const auto includeCapability = exns::find_hierarchy("Envelope.Body.GetServices.IncludeCapability", xml_tree);
		const bool isNeedIncludeCaps = includeCapability == "true" || includeCapability == "1";

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		// GetServices addresses follow the actual request transport, independently of discovery preference.
		const auto address =
				HttpServer::IsSecure(request) ? server_config_->HttpsAddress() : server_config_->PlainHttpAddress();

		auto services_config = service_configs_->get_child(GetServices);
		pt::ptree services_node;

		// here's Services are enumerates as array, so handle them manualy
		for (const auto& [key, node] : services_config)
		{
			if (!node.get<bool>("Enabled", true))
				continue;

			pt::ptree xml_service_node;
			const auto& ns = node.get<std::string>("namespace");
			if (ns == SERVICE_URI::RECEIVER && !server_config_->receiver_enabled)
				continue;
			xml_service_node.put("tds:Namespace", ns);
			xml_service_node.put("tds:XAddr", address + node.get<std::string>("XAddr"));

			static const std::unordered_map<std::string, std::string> maps = {
					{"http://www.onvif.org/ver20/ptz/wsdl", "tptz"}
			};

			pt::ptree def;
			const auto& caps = node.get_child("Capabilities", def);
			if (isNeedIncludeCaps && ns == "http://www.onvif.org/ver20/analytics/wsdl")
				xml_service_node.add_child("tds:Capabilities.tan:Capabilities", analytics::serviceCapabilities(caps));
			else if (isNeedIncludeCaps && ns == SERVICE_URI::RECORDING)
			{
				if (server_config_->recording_capabilities)
				{
					envelope_tree.put("<xmlattr>.xmlns:trc", SERVICE_URI::RECORDING);
					xml_service_node.add_child("tds:Capabilities.trc:Capabilities", *server_config_->recording_capabilities);
				}
			}
			else if (isNeedIncludeCaps && ns == RecordingSearchNamespace)
			{
				envelope_tree.put("<xmlattr>.xmlns:tse", RecordingSearchNamespace);
				xml_service_node.add_child("tds:Capabilities.tse:Capabilities", RecordingSearchCapabilities());
			}
			else if (isNeedIncludeCaps && ns == SERVICE_URI::RECEIVER)
			{
				envelope_tree.put("<xmlattr>.xmlns:trv", SERVICE_URI::RECEIVER);
				xml_service_node.add_child("tds:Capabilities.trv:Capabilities", ReceiverCapabilities());
			}
			else if (isNeedIncludeCaps && ns == SERVICE_URI::PTZ)
			{
				envelope_tree.put("<xmlattr>.xmlns:tptz", SERVICE_URI::PTZ);
				xml_service_node.add_child("tds:Capabilities.tptz:Capabilities", ptz::Capabilities());
			}
			else if (isNeedIncludeCaps && ns == SERVICE_URI::MEDIA2)
			{
				envelope_tree.put("<xmlattr>.xmlns:tr2", SERVICE_URI::MEDIA2);
				xml_service_node.add_child("tds:Capabilities.tr2:Capabilities", media2::Capabilities(
						*server_.Media2Service()->Configs(), *server_.MediaProfilesManager(), *server_config_));
			}
			else if (isNeedIncludeCaps && ns == SERVICE_URI::REPLAY)
			{
				envelope_tree.put("<xmlattr>.xmlns:trp", SERVICE_URI::REPLAY);
				xml_service_node.add_child("tds:Capabilities.trp:Capabilities", ReplayCapabilities());
			}
			else if (isNeedIncludeCaps && !caps.empty())
			{
				const auto& ns_tag = maps.at(ns);
				for (const auto& [caps_key, caps_value] : caps)
					xml_service_node.add(std::format("tds:Capabilities.{}:Capabilities.<xmlattr>.{}", ns_tag, caps_key),
															 caps_value.get_value<std::string>());
			}

			if (isNeedIncludeCaps && ns == "http://www.onvif.org/ver10/device/wsdl")
				xml_service_node.add_child("tds:Capabilities.tds:Capabilities", AuthenticationCapabilities(*server_config_));
			if (isNeedIncludeCaps && ns == "http://www.onvif.org/ver10/deviceIO/wsdl")
			{
				envelope_tree.put("<xmlattr>.xmlns:tmd", ns);
				xml_service_node.add_child("tds:Capabilities.tmd:Capabilities", DeviceIOCapabilities(server_));
			}

			xml_service_node.put("tds:Version.tt:Major", node.get<std::string>("Version.Major"));
			xml_service_node.put("tds:Version.tt:Minor", node.get<std::string>("Version.Minor"));

			services_node.add_child("tds:Service", xml_service_node);
		}

		envelope_tree.add_child("s:Body.tds:GetServicesResponse", services_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	std::shared_ptr<ServerConfigs> server_config_;
	IOnvifServer& server_;
};

struct GetScopesHandler : public OnvifRequestBase
{
	GetScopesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs)
			: OnvifRequestBase(GetScopes, auth::SECURITY_LEVELS::READ_SYSTEM, xs, configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		auto& result = envelope_tree.add_child("s:Body.tds:GetScopesResponse", {});
		for (const auto& [category, value] : service_configs_->get_child("GetScopes"))
		{
			auto& scope = result.add_child("tds:Scopes", {});
			scope.put("tt:ScopeDef", "Fixed");
			scope.put("tt:ScopeItem", "onvif://www.onvif.org/" + category + "/" + value.data());
		}

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

struct GetSystemDateAndTimeHandler : public OnvifRequestBase
{
	GetSystemDateAndTimeHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs)
			: OnvifRequestBase(GetSystemDateAndTime, auth::SECURITY_LEVELS::PRE_AUTH, xs, configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		envelope_tree.put("s:Body.tds:GetSystemDateAndTimeResponse.tds:SystemDateAndTime.tt:DateTimeType", "NTP");
		envelope_tree.put("s:Body.tds:GetSystemDateAndTimeResponse.tds:SystemDateAndTime.tt:DaylightSavings", "false");

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

namespace
{
// Resolve the three request elements with their in-scope namespace declarations.
// Empty Device operations accept no parameters or non-namespace attributes.
bool IsEmptyDeviceRequest(const std::string& xml, const std::string& name)
{
	pt::ptree tree;
	std::istringstream input(xml);
	pt::read_xml(input, tree, pt::xml_parser::trim_whitespace | pt::xml_parser::no_comments);
	std::map<std::string, std::string> namespaces;
	auto matches = [&](const auto& element, const std::string& local, const std::string& uri) {
		if (auto attrs = element.second.get_child_optional("<xmlattr>"))
			for (const auto& [key, value] : *attrs)
			{
				if (key == "xmlns")
					namespaces[""] = value.template get_value<std::string>();
				else if (key.starts_with("xmlns:"))
					namespaces[key.substr(6)] = value.template get_value<std::string>();
			}
		const auto colon = element.first.find(':');
		const auto prefix = colon == std::string::npos ? "" : element.first.substr(0, colon);
		return exns::get_element_without_ns(element.first) == local && namespaces[prefix] == uri;
	};
	if (tree.size() != 1 || !matches(tree.front(), "Envelope", "http://www.w3.org/2003/05/soap-envelope"))
		return false;
	const auto& envelope = tree.front().second;
	if (std::count_if(envelope.begin(), envelope.end(),
										[](const auto& node) { return exns::get_element_without_ns(node.first) == "Body"; }) != 1)
		return false;
	for (const auto& body : envelope)
	{
		if (exns::get_element_without_ns(body.first) != "Body")
			continue;
		if (!matches(body, "Body", "http://www.w3.org/2003/05/soap-envelope"))
			return false;
		unsigned operations = 0;
		for (const auto& operation : body.second)
		{
			if (operation.first == "<xmlattr>")
				continue;
			if (++operations != 1 || !matches(operation, name, SERVICE_URI::DEVICE) || !operation.second.data().empty())
				return false;
			for (const auto& [key, value] : operation.second)
			{
				if (key != "<xmlattr>")
					return false;
				for (const auto& [attr, ignored] : value)
					if (attr != "xmlns" && !attr.starts_with("xmlns:"))
						return false;
			}
		}
		return operations == 1;
	}
	return false;
}
} // namespace

struct GetNetworkProtocolsHandler : public OnvifRequestBase
{
	GetNetworkProtocolsHandler(const std::map<std::string, std::string>& ns, const std::shared_ptr<pt::ptree>& configs,
														 std::shared_ptr<ServerConfigs> server)
			: OnvifRequestBase("GetNetworkProtocols", auth::SECURITY_LEVELS::READ_SYSTEM, ns, configs),
				server_(std::move(server))
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		bool valid = false;
		try
		{
			valid = IsEmptyDeviceRequest(request->content.string(), name());
		}
		catch (const pt::xml_parser_error&)
		{
		}
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		if (!valid)
		{
			envelope.put("s:Body.s:Fault.s:Code.s:Value", "s:Sender");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", "ter:InvalidArgVal");
			envelope.put("s:Body.s:Fault.s:Reason.s:Text", "Expected an empty Device GetNetworkProtocols request");
			envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		}
		else
		{
			pt::ptree protocols;
			auto add = [&](const std::string& protocol, bool enabled, const std::string& port) {
				pt::ptree entry;
				entry.put("tt:Name", protocol);
				entry.put("tt:Enabled", enabled);
				entry.put("tt:Port", std::stoi(port));
				protocols.add_child("tds:NetworkProtocols", entry);
			};
			add("HTTP", server_->http_enabled_, server_->http_port_);
			add("HTTPS", server_->https_enabled_, server_->https_port_);
			add("RTSP", true, server_->rtsp_port_);
			envelope.add_child("s:Body.tds:GetNetworkProtocolsResponse", protocols);
		}
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		response->write(valid ? SimpleWeb::StatusCode::success_ok : SimpleWeb::StatusCode::client_error_bad_request,
										xml.str(), {{"Content-Type", "application/soap+xml; charset=utf-8"}});
	}

private:
	std::shared_ptr<ServerConfigs> server_;
};

struct SystemRebootHandler : public OnvifRequestBase
{
	SystemRebootHandler(const std::map<std::string, std::string>& ns, const std::shared_ptr<pt::ptree>& configs,
											const std::shared_ptr<IOnvifServer>& server)
			: OnvifRequestBase("SystemReboot", auth::SECURITY_LEVELS::UNRECOVERABLE, ns, configs),
				server_configs_(server->GetServerConfigs()), logger_(server->Logger())
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		bool valid = false;
		try
		{
			valid = IsEmptyDeviceRequest(request->content.string(), "SystemReboot");
		}
		catch (const pt::xml_parser_error&)
		{
		}
		if (!valid || !server_configs_->reboot)
		{
			envelope.put("s:Body.s:Fault.s:Code.s:Value", valid ? "s:Receiver" : "s:Sender");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", valid ? "ter:ActionNotSupported" : "ter:InvalidArgVal");
			envelope.put("s:Body.s:Fault.s:Reason.s:Text",
									 valid ? "Application reboot is unavailable" : "Expected an empty Device SystemReboot request");
			envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
			pt::ptree root;
			root.put_child("s:Envelope", envelope);
			std::ostringstream xml;
			pt::write_xml(xml, root);
			response->write(valid ? SimpleWeb::StatusCode::server_error_internal_server_error
														: SimpleWeb::StatusCode::client_error_bad_request,
											xml.str(), {{"Content-Type", "application/soap+xml; charset=utf-8"}});
			return;
		}
		envelope.put("s:Body.tds:SystemRebootResponse.tds:Message", "Application is rebooting");
		pt::ptree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		response->close_connection_after_response = true;
		utility::http::fillResponseWithHeaders(*response, xml.str());
		RebootAfterResponse(response, server_configs_, logger_);
	}

private:
	std::shared_ptr<ServerConfigs> server_configs_;
	std::shared_ptr<ILogger> logger_;
};

DeviceService::DeviceService(const std::string& service_uri, const std::string& service_name,
														 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)
{
	requestHandlers_.push_back(
			std::make_shared<GetServiceCapabilitiesHandler>(xml_namespaces_, configs_ptree_, srv->GetServerConfigs()));
	requestHandlers_.push_back(std::make_shared<GetCapabilitiesHandler>(xml_namespaces_, configs_ptree_,
		*srv->GetServerConfigs(), srv->ServerAddress(), *srv->MediaProfilesManager()));
	requestHandlers_.push_back(std::make_shared<GetDeviceInformationHandler>(xml_namespaces_, configs_ptree_));
	requestHandlers_.push_back(
			std::make_shared<GetNetworkProtocolsHandler>(xml_namespaces_, configs_ptree_, srv->GetServerConfigs()));
	requestHandlers_.push_back(std::make_shared<GetNetworkInterfacesHandler>(xml_namespaces_, configs_ptree_));
	requestHandlers_.push_back(std::make_shared<GetRelayOutputsHandler>(xml_namespaces_, configs_ptree_));
	requestHandlers_.push_back(
			std::make_shared<GetServicesHandler>(xml_namespaces_, configs_ptree_, srv));
	requestHandlers_.push_back(std::make_shared<GetScopesHandler>(xml_namespaces_, configs_ptree_));
	requestHandlers_.push_back(std::make_shared<GetSystemDateAndTimeHandler>(xml_namespaces_, configs_ptree_));
	requestHandlers_.push_back(std::make_shared<SystemRebootHandler>(xml_namespaces_, configs_ptree_, srv));
}
} // namespace osrv
