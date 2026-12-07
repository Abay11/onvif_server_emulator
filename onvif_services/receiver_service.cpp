#include "receiver_service.h"
#include "../Server.h"
#include "../onvif/OnvifRequest.h"
#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"

#include <boost/property_tree/xml_parser.hpp>
#include <glib.h>

#include <sstream>

namespace osrv
{
namespace
{
using Archive = RecordingArchive;
using Tree = Archive::Tree;
using utility::soap::ArgumentReader;
using utility::soap::TypesNamespace;
const auto& Namespace = SERVICE_URI::RECEIVER;

std::unique_ptr<GUri, decltype(&g_uri_unref)> ParseUri(std::string_view uri)
{
	return {g_uri_parse(std::string(uri).c_str(), G_URI_FLAGS_ENCODED, nullptr), g_uri_unref};
}

bool ValidMode(std::string_view mode)
{
	return mode == "NeverConnect" || mode == "AlwaysConnect" || mode == "AutoConnect";
}

[[noreturn]] void BadConfiguration(const char* reason)
{
	throw Archive::Fault(Archive::Error::BadConfiguration, reason);
}

Archive::ReceiverRecord::Configuration ReadConfiguration(ArgumentReader config)
{
	config.Contents();
	Archive::ReceiverRecord::Configuration result;
	result.mode = config.Required("Mode", TypesNamespace).Text();
	result.uri = config.Required("MediaUri", TypesNamespace).Text(MaximumReceiverUriLength);
	auto setup = config.Required("StreamSetup", TypesNamespace);
	setup.Contents();
	const auto stream = setup.Required("Stream", TypesNamespace).Text();
	auto transport = setup.Required("Transport", TypesNamespace);
	transport.Contents();
	result.transport = transport.Required("Protocol", TypesNamespace).Text();
	transport.Finish();
	setup.Finish();
	config.Finish();
	if (!ValidMode(result.mode) || stream != "RTP-Unicast" ||
		(result.transport != "UDP" && result.transport != "RTSP" && result.transport != "HTTP"))
		BadConfiguration("Unsupported Receiver mode or transport");
	if (ReceiverGstreamerUri(result.uri, result.transport).empty())
		BadConfiguration("Invalid Receiver media URI");
	return result;
}

Tree ReceiverXml(const Archive::ReceiverRecord& receiver)
{
	Tree item, config;
	item.put("tt:Token", receiver.token);
	config.put("tt:Mode", receiver.configuration.mode);
	config.put("tt:MediaUri", receiver.configuration.uri);
	config.put("tt:StreamSetup.tt:Stream", "RTP-Unicast");
	config.put("tt:StreamSetup.tt:Transport.tt:Protocol", receiver.configuration.transport);
	item.put_child("tt:Configuration", config);
	return item;
}

class Request : public OnvifRequestBase
{
public:
	Request(const std::string& operation, auth::SECURITY_LEVELS access, const std::map<std::string, std::string>& ns,
			const std::shared_ptr<Tree>& config, IOnvifServer& server)
		: OnvifRequestBase(operation, access, ns, config), server_(server)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		using namespace utility::soap;
		auto envelope = getEnvelopeTree(ns_);
		auto& body = envelope.add_child("s:Body", {});
		auto* writer = utility::http::NoErrorDefaultWriter;
		try
		{
			Tree document;
			pt::read_xml(request->content, document, pt::xml_parser::no_comments);
			const auto operation = ReadOperation(document, name(), Namespace);
			const auto type = request->header.find("Content-Type");
			const auto contentType = type == request->header.end() ? std::string_view{} : type->second;
			if (!CheckAction(operation, contentType, Namespace + "/" + name()))
			{
				AddFault(body, "s:Sender", "ter:ActionNotSupported", "", "SOAP action does not match the operation");
				writer = utility::http::ClientErrorDefaultWriter;
			}
			else
				body.add_child("trv:" + name() + "Response", Run(ArgumentReader(operation)));
		}
		catch (RequestFault fault)
		{
			AddRequestFault(body, fault);
			writer = utility::http::ClientErrorDefaultWriter;
		}
		catch (const Archive::Fault& fault)
		{
			using Error = Archive::Error;
			const bool receiver = fault.reason == Error::MaxReceivers || fault.reason == Error::ReceiverInUse;
			const auto* detail = fault.reason == Error::NoReceiver ? "ter:UnknownToken" :
				fault.reason == Error::MaxReceivers ? "ter:MaxReceivers" :
				fault.reason == Error::ReceiverInUse ? "ter:CannotDeleteReceiver" : "ter:BadConfiguration";
			AddFault(body, receiver ? "s:Receiver" : "s:Sender", receiver ? "ter:Action" : "ter:InvalidArgVal",
					 detail, fault.what());
			writer = receiver ? utility::http::ServerErrorDefaultWriter : utility::http::ClientErrorDefaultWriter;
		}
		Tree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(), writer);
	}

private:
	Tree Run(ArgumentReader args)
	{
		auto& archive = *server_.GetServerConfigs()->archive;
		Tree result;
		const auto& operation = name();
		if (operation == "GetServiceCapabilities")
		{
			args.Finish();
			result.put_child("trv:Capabilities", ReceiverCapabilities());
		}
		else if (operation == "GetReceivers")
		{
			args.Finish();
			for (const auto& receiver : archive.Receivers())
				result.add_child("trv:Receivers", ReceiverXml(receiver));
		}
		else if (operation == "CreateReceiver")
		{
			auto config = ReadConfiguration(args.Required("Configuration", Namespace));
			args.Finish();
			result.put_child("trv:Receiver", ReceiverXml(archive.CreateReceiver(std::move(config))));
		}
		else
		{
			const auto token = args.Required("ReceiverToken", Namespace).Text(64);
			if (operation == "ConfigureReceiver")
			{
				auto config = ReadConfiguration(args.Required("Configuration", Namespace));
				args.Finish();
				archive.ConfigureReceiver(token, std::move(config));
			}
			else if (operation == "SetReceiverMode")
			{
				auto mode = args.Required("Mode", Namespace).Text();
				args.Finish();
				if (!ValidMode(mode))
					BadConfiguration("Invalid Receiver mode");
				archive.SetReceiverMode(token, std::move(mode));
			}
			else
			{
				args.Finish();
				if (operation == "DeleteReceiver")
					archive.DeleteReceiver(token);
				else
				{
					const auto receiver = archive.GetReceiver(token);
					if (operation == "GetReceiver")
						result.put_child("trv:Receiver", ReceiverXml(receiver));
					else
					{
						result.put("trv:ReceiverState.tt:State", receiver.state);
						result.put("trv:ReceiverState.tt:AutoCreated", receiver.automatic ? "true" : "false");
					}
				}
			}
		}
		return result;
	}

	IOnvifServer& server_;
};
} // namespace

std::string ReceiverPublicUri(std::string_view uri)
{
	const auto parsed = ParseUri(uri);
	if (!parsed)
		return {};
	// User information and opaque query parameters may contain credentials.
	const auto safe = std::unique_ptr<gchar, decltype(&g_free)>(
		g_uri_to_string_partial(parsed.get(), static_cast<GUriHideFlags>(G_URI_HIDE_USERINFO | G_URI_HIDE_QUERY)), g_free);
	return safe ? safe.get() : "";
}

std::string ReceiverGstreamerUri(std::string_view uri, std::string_view transport)
{
	if (uri.empty() || uri.size() > MaximumReceiverUriLength ||
		std::ranges::any_of(uri, [](char value) { return g_ascii_isspace(value) || g_ascii_iscntrl(value); }))
		return {};
	const auto parsed = ParseUri(uri);
	if (!parsed || !g_uri_get_host(parsed.get()) || !*g_uri_get_host(parsed.get()) || g_uri_get_fragment(parsed.get()) ||
		g_uri_get_port(parsed.get()) == 0)
		return {};
	const std::string_view scheme = g_uri_get_scheme(parsed.get());
	const bool secure = scheme == "rtsps" || scheme == "https";
	const bool rtsp = scheme == "rtsp" || scheme == "rtsps";
	if (!rtsp && (transport != "HTTP" || (scheme != "http" && scheme != "https")))
		return {};
	if (transport != "HTTP")
		return std::string(uri);
	const auto port = g_uri_get_port(parsed.get());
	const auto tunneled = std::unique_ptr<gchar, decltype(&g_free)>(
		g_uri_join(G_URI_FLAGS_ENCODED, secure ? "rtspsh" : "rtsph", g_uri_get_userinfo(parsed.get()),
			g_uri_get_host(parsed.get()), port < 0 ? (secure ? 443 : 80) : port, g_uri_get_path(parsed.get()),
			g_uri_get_query(parsed.get()), nullptr), g_free);
	return tunneled ? tunneled.get() : "";
}

pt::ptree ReceiverCapabilities()
{
	Tree result;
	result.put("<xmlattr>.RTP_Multicast", "false");
	result.put("<xmlattr>.RTP_TCP", "false");
	result.put("<xmlattr>.RTP_RTSP_TCP", "true");
	result.put("<xmlattr>.SupportedReceivers", Archive::ReceiverCapacity);
	result.put("<xmlattr>.MaximumRTSPURILength", MaximumReceiverUriLength);
	return result;
}

ReceiverService::ReceiverService(const std::string& uri, const std::string& name, std::shared_ptr<IOnvifServer> server)
	: IOnvifService(uri, name, server)
{
	for (const auto* operation : {"GetReceivers", "GetReceiver", "GetReceiverState"})
		requestHandlers_.push_back(std::make_shared<Request>(operation, auth::SECURITY_LEVELS::READ_MEDIA, xml_namespaces_,
															 configs_ptree_, *server));
	for (const auto* operation : {"CreateReceiver", "DeleteReceiver", "ConfigureReceiver", "SetReceiverMode"})
		requestHandlers_.push_back(std::make_shared<Request>(operation, auth::SECURITY_LEVELS::ACTUATE, xml_namespaces_,
															 configs_ptree_, *server));
	requestHandlers_.push_back(std::make_shared<Request>("GetServiceCapabilities", auth::SECURITY_LEVELS::PRE_AUTH,
														 xml_namespaces_, configs_ptree_, *server));
}
} // namespace osrv
