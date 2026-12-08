#include "receiver_service.h"
#include "../Server.h"
#include "../onvif/OnvifRequest.h"
#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"

#include <boost/property_tree/xml_parser.hpp>
#include <glib.h>

#include <arpa/inet.h>
#include <net/if.h>

#include <charconv>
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

using Uri = std::unique_ptr<GUri, decltype(&g_uri_unref)>;
using GString = std::unique_ptr<gchar, decltype(&g_free)>;
constexpr auto UriFlags = static_cast<GUriFlags>(G_URI_FLAGS_ENCODED | G_URI_FLAGS_HAS_PASSWORD);

template<typename Number>
bool ReadPositiveDecimal(std::string_view text, Number& number)
{
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
	return error == std::errc{} && end == text.data() + text.size() && number != 0;
}

std::string NormalizeUri(std::string_view uri)
{
	const auto scheme = uri.find("://");
	if (scheme == std::string_view::npos)
		return {};
	const auto start = scheme + 3;
	const auto authority = uri.substr(start, uri.find_first_of("/?#", start) - start);
	const auto userInfo = authority.rfind('@');
	const auto hostStart = userInfo == std::string_view::npos ? 0 : userInfo + 1;
	const auto host = authority.substr(hostStart);
	if (host.ends_with(':'))
		return {};
	if (host.starts_with('[') || std::ranges::count(host, ':') < 2)
		return std::string(uri);

	// The Recording Control test tool sends an unbracketed IPv6 address with a numeric zone and port.
	const auto zone = host.find('%');
	const auto port = host.rfind(':');
	if (zone == std::string_view::npos || port <= zone)
		return {};
	unsigned int index = 0;
	unsigned short portNumber = 0;
	const std::string address(host.substr(0, zone));
	in6_addr binary{};
	if (inet_pton(AF_INET6, address.c_str(), &binary) != 1 || !IN6_IS_ADDR_LINKLOCAL(&binary) ||
		!ReadPositiveDecimal(host.substr(zone + 1, port - zone - 1), index) ||
		!ReadPositiveDecimal(host.substr(port + 1), portNumber))
		return {};
	return std::string(uri.substr(0, start + hostStart)) + "[" + address + "%25" + std::to_string(index) +
		"]" + std::string(host.substr(port)) + std::string(uri.substr(start + authority.size()));
}

std::string_view ScopeZone(std::string_view host)
{
	const auto delimiter = host.find('%');
	if (host.find(':') == std::string_view::npos || delimiter == std::string_view::npos)
		return {};
	return host.substr(delimiter + 1);
}

bool NumericZone(std::string_view zone)
{
	return std::ranges::all_of(zone, [](char c) { return g_ascii_isdigit(c); });
}

Uri ParseUri(std::string_view uri)
{
	if (uri.empty() || uri.size() > MaximumReceiverUriLength ||
		std::ranges::any_of(uri, [](char value) { return g_ascii_isspace(value) || g_ascii_iscntrl(value); }))
		return {nullptr, g_uri_unref};
	const auto normalized = NormalizeUri(uri);
	Uri parsed{g_uri_parse(normalized.c_str(), UriFlags, nullptr), g_uri_unref};
	if (!parsed || !g_uri_get_host(parsed.get()) || !*g_uri_get_host(parsed.get()) ||
		g_uri_get_fragment(parsed.get()) || g_uri_get_port(parsed.get()) == 0)
		return {nullptr, g_uri_unref};
	if (const auto zone = ScopeZone(g_uri_get_host(parsed.get())); !zone.empty())
	{
		unsigned int index = 0;
		if (NumericZone(zone) ? !ReadPositiveDecimal(zone, index) :
			!std::ranges::all_of(zone, [](char c) { return g_ascii_isalnum(c) || c == '_' || c == '.' || c == '-'; }))
			return {nullptr, g_uri_unref};
	}
	return parsed;
}

bool RtspScheme(std::string_view scheme)
{
	return scheme == "rtsp" || scheme == "rtsps";
}

bool ValidTransportUri(GUri* uri, std::string_view transport)
{
	const std::string_view scheme = g_uri_get_scheme(uri);
	return RtspScheme(scheme) || (transport == "HTTP" && (scheme == "http" || scheme == "https"));
}

std::string RenderUri(GUri* uri, const char* scheme, int port, const char* query)
{
	std::string host = g_uri_get_host(uri);
	if (const auto zone = host.find('%'); host.find(':') != std::string::npos && zone != std::string::npos)
		host.replace(zone, 1, "%25");
	const GString rendered{g_uri_join(UriFlags, scheme, nullptr, host.c_str(), port, g_uri_get_path(uri), query, nullptr),
		g_free};
	return rendered ? rendered.get() : "";
}

bool LocalScopeExists(std::string_view host)
{
	const auto zone = ScopeZone(host);
	if (zone.empty())
		return true;
	if (NumericZone(zone))
	{
		unsigned int index = 0;
		char name[IF_NAMESIZE];
		return ReadPositiveDecimal(zone, index) && if_indextoname(index, name);
	}
	return if_nametoindex(std::string(zone).c_str()) != 0;
}

std::optional<std::string> DecodeCredential(const char* value)
{
	const GString decoded{value ? g_uri_unescape_string(value, nullptr) : nullptr, g_free};
	return decoded ? std::optional<std::string>{decoded.get()} : std::nullopt;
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
	const auto uri = ParseUri(result.uri);
	if (!uri || !ValidTransportUri(uri.get(), result.transport))
		BadConfiguration("Invalid Receiver media URI");
	return result;
}

Tree ReceiverXml(const Archive::ReceiverRecord& receiver)
{
	Tree item, config;
	item.put("tt:Token", receiver.token);
	config.put("tt:Mode", receiver.configuration.mode);
	config.put("tt:MediaUri", NormalizeUri(receiver.configuration.uri));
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
	return RenderUri(parsed.get(), g_uri_get_scheme(parsed.get()), g_uri_get_port(parsed.get()), nullptr);
}

std::optional<ReceiverTarget> ResolveReceiverTarget(std::string_view uri, std::string_view transport)
{
	const auto parsed = ParseUri(uri);
	if (!parsed || !ValidTransportUri(parsed.get(), transport) || !LocalScopeExists(g_uri_get_host(parsed.get())))
		return std::nullopt;
	auto scheme = g_uri_get_scheme(parsed.get());
	auto port = g_uri_get_port(parsed.get());
	if (transport == "HTTP")
	{
		const bool secure = std::string_view(scheme) == "rtsps" || std::string_view(scheme) == "https";
		scheme = secure ? "rtspsh" : "rtsph";
		if (port < 0)
			port = secure ? 443 : 80;
	}
	return ReceiverTarget{RenderUri(parsed.get(), scheme, port, g_uri_get_query(parsed.get())),
		DecodeCredential(g_uri_get_user(parsed.get())), DecodeCredential(g_uri_get_password(parsed.get()))};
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
