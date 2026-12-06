#include "replay_control_service.h"
#include "../onvif/Recording.h"
#include "../utility/MetadataConfiguration.h"
#include "../utility/StreamTransport.h"
#include "../utility/XmlParser.h"
#include <algorithm>
#include <ranges>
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
	capabilities.put("<xmlattr>.SessionTimeoutRange",
			std::to_string(replay::MinSessionTimeout) + " " + std::to_string(replay::MaxSessionTimeout));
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

constexpr auto TypesNamespace = "http://www.onvif.org/ver10/schema";

auto Elements(const pt::ptree& node)
{
	return node | std::views::filter([](const auto& child) { return child.first != "<xmlattr>"; });
}

bool HasText(const pt::ptree& node)
{
	return node.data().find_first_not_of(" \t\r\n") != std::string::npos;
}

bool HasAttributes(const pt::ptree& node)
{
	const auto attributes = node.get_child_optional("<xmlattr>");
	return attributes && std::ranges::any_of(*attributes, [](const auto& attribute) {
		return attribute.first != "xmlns" && !attribute.first.starts_with("xmlns:");
	});
}

enum class RequestFault { TagMismatch, InvalidArgs };

struct ReplayRequest
{
	const pt::ptree* envelope;
	const pt::ptree* body;
	const pt::ptree* operation;
};

ReplayRequest ReadOperation(const pt::ptree& document, const std::string& name)
{
	const auto& envelope = document.front();
	const auto body = exns::find("Body", envelope.second);
	if (!Matches(envelope, "Envelope", SoapNamespace, {&envelope.second}) || body == envelope.second.not_found() ||
			!Matches(*body, "Body", SoapNamespace, {&body->second, &envelope.second}))
		throw RequestFault::TagMismatch;

	auto operations = Elements(body->second);
	const auto operation = operations.begin();
	if (operation == operations.end() ||
			!Matches(*operation, name, SERVICE_URI::REPLAY, {&operation->second, &body->second, &envelope.second}))
		throw RequestFault::TagMismatch;
	if (std::next(operation) != operations.end() || HasText(body->second) ||
			HasText(operation->second) || HasAttributes(operation->second))
		throw RequestFault::InvalidArgs;
	return {&envelope.second, &body->second, &operation->second};
}

unsigned ReadSessionTimeout(const ReplayRequest& request)
{
	auto arguments = Elements(*request.operation);
	const auto configuration = arguments.begin();
	if (configuration == arguments.end() || std::next(configuration) != arguments.end())
		throw RequestFault::InvalidArgs;
	const auto& config = configuration->second;
	if (!Matches(*configuration, "Configuration", SERVICE_URI::REPLAY,
				 {&config, request.operation, request.body, request.envelope}))
		throw RequestFault::TagMismatch;

	auto parameters = Elements(config);
	const auto timeout = parameters.begin();
	if (timeout == parameters.end() || HasText(config))
		throw RequestFault::InvalidArgs;
	const auto& value = timeout->second;
	const auto isSessionTimeout = [&](const auto& element) {
		return Matches(element, "SessionTimeout", TypesNamespace,
				{&element.second, &config, request.operation, request.body, request.envelope});
	};
	if (!isSessionTimeout(*timeout))
		throw RequestFault::TagMismatch;
	const auto extensions = std::ranges::subrange(std::next(timeout), parameters.end());
	if (std::ranges::any_of(extensions, isSessionTimeout) || HasAttributes(value) || !Elements(value).empty())
		throw RequestFault::InvalidArgs;

	const auto parsed = replay::ParseSessionTimeout(value.data());
	if (parsed.status == replay::DurationStatus::Malformed)
		throw RequestFault::InvalidArgs;
	if (parsed.status == replay::DurationStatus::Unsupported || !extensions.empty() || HasAttributes(config))
		throw metadata::Fault("ConfigModify", "Unsupported replay configuration");
	return parsed.seconds;
}

enum class Operation { Capabilities, GetConfiguration, SetConfiguration };

class ReplayControlHandler : public OnvifRequestBase
{
public:
	ReplayControlHandler(const std::string& name, auth::SECURITY_LEVELS security,
						 const std::map<std::string, std::string>& ns, const std::shared_ptr<pt::ptree>& configs,
						 const std::shared_ptr<ServerConfigs>& server, Operation operation)
			: OnvifRequestBase(name, security, ns, configs), server_(server), operation_(operation)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree document;
		std::istringstream input(request->content.string());
		pt::read_xml(input, document, pt::xml_parser::no_comments);

		auto namespaces = ns_;
		namespaces["s"] = SoapNamespace;
		namespaces["trp"] = SERVICE_URI::REPLAY;
		namespaces["tt"] = TypesNamespace;
		namespaces["ter"] = "http://www.onvif.org/ver10/error";
		auto envelope = utility::soap::getEnvelopeTree(namespaces);
		auto& body = envelope.add_child("s:Body", {});
		bool failed = false;
		try
		{
			const auto replayRequest = ReadOperation(document, name());
			if (operation_ == Operation::SetConfiguration)
				server_->replay_session_timeout.store(ReadSessionTimeout(replayRequest));
			else if (!Elements(*replayRequest.operation).empty())
				throw RequestFault::InvalidArgs;

			auto& result = body.add_child("trp:" + name() + "Response", {});
			if (operation_ == Operation::Capabilities)
				result.add_child("trp:Capabilities", ReplayCapabilities());
			else if (operation_ == Operation::GetConfiguration)
				result.put("trp:Configuration.tt:SessionTimeout",
						"PT" + std::to_string(server_->replay_session_timeout.load()) + "S");
		}
		catch (RequestFault fault)
		{
			failed = true;
			const bool tagMismatch = fault == RequestFault::TagMismatch;
			body.put("s:Fault.s:Code.s:Value", "s:Sender");
			body.put("s:Fault.s:Code.s:Subcode.s:Value", tagMismatch ? "ter:TagMismatch" : "ter:InvalidArgs");
			body.put("s:Fault.s:Reason.s:Text", tagMismatch ? "Tag Mismatch" : "Invalid Args");
			body.put("s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		}

		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(),
				failed ? utility::http::ClientErrorDefaultWriter : utility::http::NoErrorDefaultWriter);
	}

private:
	const std::shared_ptr<ServerConfigs> server_;
	const Operation operation_;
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
	const auto server = srv->GetServerConfigs();
	requestHandlers_.push_back(std::make_shared<ReplayControlHandler>("GetServiceCapabilities",
			auth::SECURITY_LEVELS::PRE_AUTH, xml_namespaces_, configs_ptree_, server, Operation::Capabilities));
	requestHandlers_.push_back(std::make_shared<ReplayControlHandler>("GetReplayConfiguration",
			auth::SECURITY_LEVELS::READ_MEDIA, xml_namespaces_, configs_ptree_, server, Operation::GetConfiguration));
	requestHandlers_.push_back(std::make_shared<ReplayControlHandler>("SetReplayConfiguration",
			auth::SECURITY_LEVELS::ACTUATE, xml_namespaces_, configs_ptree_, server, Operation::SetConfiguration));
	requestHandlers_.push_back(std::make_shared<GetReplayHandler>(
			xml_namespaces_, srv->GetServerConfigs(), configs_ptree_, srv->ConfigsPath()));
}
} // namespace osrv
