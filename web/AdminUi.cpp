#include "PtzUi.h"
#include "OsdUi.h"
#include "AdminUi.h"
#include "WebAuthentication.h"
#include "../Server.h"
#include "../HttpServer.h"
#include "../include/onvif_services/service_configs.h"
#include "../onvif_services/IOnvifService.h"
#include "../onvif_services/event_service.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/ApplicationReboot.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/OsdCatalog.h"
#include "../utility/DeviceIo.h"
#include "../utility/ChannelTopology.h"
#include "AdminAssets.h"
#include "DetectorUi.h"
#include "ConfigurationUi.h"
#include <system_error>
#include "../utility/ConfigValidation.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <glib.h>
#include <map>
#include <regex>
#include <sstream>
#include <unistd.h>

namespace osrv
{
namespace
{
using Tree = boost::property_tree::ptree;
using Status = SimpleWeb::StatusCode;
using Response = std::shared_ptr<HttpServer::Response>;
using Request = std::shared_ptr<HttpServer::Request>;

struct Page
{
	std::string_view path;
	std::string_view label;
	std::string_view icon;
	std::string_view content;
	std::string_view script = {};

	std::string_view Id() const
	{
		const auto slug = path.substr(std::string_view("/admin/").size());
		return slug.empty() ? "overview" : slug;
	}
};

constexpr Page Pages[] = {
	{"/admin/", "Overview", "▦", admin_assets::page::Overview},
	{"/admin/configuration", "Configuration", "≡", admin_assets::page::Configuration, "configuration.js"},
	{"/admin/channels", "NVR Channels", "⊞", admin_assets::page::Channels, "configuration.js"},
	{"/admin/network", "Network configuration", "⌘", admin_assets::page::Network, "configuration.js"},
	{"/admin/users", "Users &amp; authentication", "♙", admin_assets::page::Users, "users.js"},
	{"/admin/recordings", "Recording Storage", "▣", admin_assets::page::Recordings, "configuration.js"},
	{"/admin/ptz", "PTZ", "⊹", admin_assets::page::Ptz, "ptz.js"},
	{"/admin/io", "Input / Output", "↔", admin_assets::page::Io, "io.js"},
	{"/admin/detectors", "Detectors", "◇", admin_assets::page::Detectors, "detectors.js"},
	{"/admin/journal", "Event journal", "☷", admin_assets::page::Journal, "journal.js"},
	{"/admin/system", "System", "⏻", admin_assets::page::System},
};

std::string RenderPage(const Page& selected)
{
	std::ostringstream navigation, scripts;
	for (const auto& page : Pages)
	{
		navigation << "      <a class=\"nav-link\" href=\"" << page.path << '"';
		if (&page == &selected)
			navigation << " aria-current=\"page\"";
		navigation << "><span aria-hidden=\"true\">" << page.icon << "</span> " << page.label << "</a>\n";
	}
	if (!selected.script.empty())
		scripts << "  <script src=\"/admin/" << selected.script << "\" defer></script>\n";
	if (selected.Id() == "channels")
		scripts << "  <script src=\"/admin/osd.js\" defer></script>\n";
	std::string html(admin_assets::Shell);
	for (const auto& [placeholder, value] :
			{std::pair{"%TITLE%", std::string(selected.label)}, {"%NAVIGATION%", navigation.str()},
			 {"%SCRIPTS%", scripts.str()}, {"%CONTENT%", std::string(selected.content)}})
		html.replace(html.find(placeholder), std::char_traits<char>::length(placeholder), value);
	return html;
}

std::string RenderNavigationScript()
{
	std::ostringstream script;
	script << "\"use strict\";\nconst adminPages = new Map([\n";
	for (const auto& page : Pages)
		script << "  [\"" << page.Id() << "\", \"" << page.path << "\"],\n";
	script << "]);\n";
	return script.str();
}

SimpleWeb::CaseInsensitiveMultimap Headers(const std::string& content_type)
{
	return {{"Content-Type", content_type},
					{"Cache-Control", "no-store"},
					{"X-Content-Type-Options", "nosniff"},
					{"X-Frame-Options", "DENY"},
					{"Referrer-Policy", "no-referrer"},
					{"Content-Security-Policy", "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; "
																			"img-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'"}};
}

void Json(const Response& response, Status status, const std::string& body)
{
	response->close_connection_after_response = true;
	auto headers = Headers("application/json; charset=utf-8");
	headers.emplace("Content-Length", std::to_string(body.size()));
	headers.emplace("Connection", "close");
	response->write(status, body, headers);
}

std::string Encode(const Tree& tree)
{
	std::ostringstream json;
	boost::property_tree::write_json(json, tree, false);
	return json.str();
}

std::string EncodeArray(const Tree& tree)
{
	std::string result = "[";
	for (const auto& [_, item] : tree)
	{
		if (result.size() > 1)
			result += ',';
		result += Encode(item);
	}
	return result + "]";
}

std::string IoConfigurationJson(const device_io::Configuration& config)
{
	Tree inputs, simulation;
	for (const auto& port : config.inputs)
	{
		Tree item;
		item.put("token", port.token);
		inputs.push_back({"", std::move(item)});
	}
	std::string relayItems = "[";
	for (const auto& port : config.relays)
	{
		Tree item, links;
		item.put("token", port.token);
		item.put("settings.mode", port.settings.mode == device_io::RelayMode::Monostable ? "Monostable" : "Bistable");
		item.put("settings.idleState", port.settings.idleClosed ? "closed" : "open");
		item.put("settings.delayMilliseconds", port.settings.delay.count());
		for (const auto& token : port.inputs)
			links.push_back({"", Tree(token)});
		if (!links.empty())
			item.put_child("inputs", links);
		if (relayItems.size() > 1)
			relayItems += ',';
		const auto encoded = Encode(item);
		relayItems += links.empty() ? "{\"inputs\":[]," + encoded.substr(1) : encoded;
	}
	simulation.put("enabled", config.simulation.enabled);
	simulation.put("automatic", config.simulation.automatic);
	simulation.put("interval", config.simulation.interval.count());
	return "{\"revision\":\"" + std::to_string(config.revision) + "\",\"pendingInputs\":" +
			std::to_string(config.pendingInputs) + ",\"pendingRelays\":" + std::to_string(config.pendingRelays) +
			",\"maxPorts\":" + std::to_string(device_io::Controller::MaxPorts) + ",\"simulation\":" + Encode(simulation) +
			",\"inputs\":" + EncodeArray(inputs) + ",\"relays\":" + relayItems + "]}";
}

std::string IoStatusJson(const device_io::Snapshot& snapshot)
{
	Tree inputs, relays;
	for (const auto& port : snapshot.inputs)
	{
		Tree item;
		item.put("token", port.token);
		item.put("active", port.active);
		inputs.push_back({"", std::move(item)});
	}
	for (const auto& port : snapshot.relays)
	{
		Tree item;
		item.put("token", port.token);
		item.put("active", port.active);
		item.put("closed", port.closed);
		relays.push_back({"", std::move(item)});
	}
	return "{\"inputs\":" + EncodeArray(inputs) + ",\"relays\":" + EncodeArray(relays) + "}";
}

struct IoRelayEdits
{
	device_io::Wiring wiring;
	device_io::RelaySettingsByToken settings;
};

IoRelayEdits ReadIoRelayEdits(const Tree& command)
{
	IoRelayEdits result;
	const auto& relays = command.get_child("relays");
	if (!relays.data().empty())
		throw std::invalid_argument("Provide an array of relay wiring");
	for (const auto& [key, relay] : relays)
	{
		if (!key.empty() || !relay.data().empty())
			throw std::invalid_argument("Invalid relay wiring entry");
		const auto token = relay.get<std::string>("token");
		auto [link, unique] = result.wiring.try_emplace(token);
		if (!unique)
			throw std::invalid_argument("Duplicate Relay Output token");
		const auto& inputs = relay.get_child("inputs");
		if (!inputs.data().empty())
			throw std::invalid_argument("Provide an array of linked input tokens");
		for (const auto& [inputKey, input] : inputs)
		{
			if (!inputKey.empty() || !input.empty())
				throw std::invalid_argument("Invalid Digital Input link");
			link->second.push_back(input.data());
		}
		if (const auto properties = relay.get_child_optional("settings"))
		{
			const auto mode = properties->get<std::string>("mode");
			const auto idle = properties->get<std::string>("idleState");
			const auto delay = std::chrono::milliseconds(properties->get<std::int64_t>("delayMilliseconds"));
			if ((mode != "Bistable" && mode != "Monostable") || (idle != "open" && idle != "closed"))
				throw std::invalid_argument("Invalid relay mode or idle state");
			if (delay.count() < 0 || delay > device_io::MaxRelayDelay)
				throw std::invalid_argument("Unsupported relay delay");
			result.settings.emplace(token, device_io::RelaySettings{
					mode == "Monostable" ? device_io::RelayMode::Monostable : device_io::RelayMode::Bistable,
					delay, idle == "closed"});
		}
	}
	return result;
}

RecordingArchive::Time FillTime(const std::string& value)
{
	static const std::regex utc(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,6})?Z$)");
	if (!std::regex_match(value, utc))
		throw std::invalid_argument("Enter UTC start and end timestamps with a Z suffix");
	std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(g_date_time_new_from_iso8601(value.c_str(), nullptr),
																g_date_time_unref);
	if (!date)
		throw std::invalid_argument("The fill period contains an invalid date or time");
	using namespace std::chrono;
	using Time = RecordingArchive::Time;
	const auto stamp = seconds{g_date_time_to_unix(date.get())} + microseconds{g_date_time_get_microsecond(date.get())};
	if (stamp < ceil<microseconds>(Time::min().time_since_epoch()) ||
		stamp > floor<microseconds>(Time::max().time_since_epoch()))
		throw std::invalid_argument("The fill period is outside the supported timestamp range");
	return Time{stamp};
}

void FillRecordings(IOnvifServer& server, RecordingArchive& archive, const Tree& command)
{
	using Template = RecordingArchive::Template;
	const auto start = FillTime(command.get<std::string>("start"));
	const auto end = FillTime(command.get<std::string>("end"));
	const auto& settings = command.get_child("template");
	const auto kind = settings.get<std::string>("kind");
	Template selected;
	if (kind == "randomized")
	{
		using Seconds = std::chrono::seconds;
		selected = {Template::Kind::Randomized, Seconds{settings.get<long long>("recordingMin")},
					Seconds{settings.get<long long>("recordingMax")}, Seconds{settings.get<long long>("gapMin")},
					Seconds{settings.get<long long>("gapMax")}};
	}
	else if (kind != "continuous")
		throw std::invalid_argument("Choose a continuous or randomized recording template");
	const auto snapshot = archive.Read();
	std::vector<RecordingArchive::Source> sources;
	const auto& selection = command.get_child("channels");
	for (const auto& [key, item] : selection)
	{
		if (!key.empty())
			throw std::invalid_argument("Provide an array of selected channels");
		const auto channel = item.get<std::string>("channel");
		const auto existing = std::ranges::find_if(snapshot.entries, [&](const auto& entry) {
			return entry.source.channel == channel;
		});
		const auto profile = item.get_optional<std::string>("profile");
		if (existing != snapshot.entries.end())
		{
			if (profile && *profile != existing->source.profile)
				throw std::invalid_argument("The recording for " + channel + " is bound to a different profile");
			sources.push_back(existing->source);
			continue;
		}
		auto source = profile ? server.RecordingSource(channel, *profile) : std::nullopt;
		if (!source)
			throw std::invalid_argument("Select an available media profile for " + channel);
		sources.push_back(std::move(*source));
	}
	archive.Fill(sources, start, end, selected);
}

std::string Authentication(AUTH_SCHEME scheme)
{
	switch (scheme)
	{
	case AUTH_SCHEME::DIGEST:
		return "digest";
	case AUTH_SCHEME::WSS:
		return "ws-security";
	case AUTH_SCHEME::DIGEST_WSS:
		return "digest/ws-security";
	default:
		return "none";
	}
}

// Explicit field selection keeps account credentials and arbitrary config content
// out of this unauthenticated API. Files are sampled at registration, never on GET.
Tree Settings(IOnvifServer& server)
{
	const auto cfg = server.GetServerConfigs();
	const auto common = static_cast<std::shared_ptr<Tree>>(ServiceConfigs("common", server.ConfigsPath()));
	const auto discovery = static_cast<std::shared_ptr<Tree>>(ServiceConfigs("discovery", server.ConfigsPath()));
	const auto events = static_cast<std::shared_ptr<Tree>>(ServiceConfigs("event", server.ConfigsPath()));
	Tree settings;
	settings.put("application.configuration_directory", server.ConfigsPath());
	settings.put("application.logging_level", server.Logger()->GetLogLevel());
	settings.put("application.logging_output", common->get<std::string>("loggingOutput"));
	settings.put("application.onvif_authentication", Authentication(cfg->auth_scheme_));
	settings.put("application.web_authentication", "administrator-session");
	settings.put("network.bind_ipv4", cfg->ipv4_address_);
	settings.put("network.http_port", cfg->http_port_);
	settings.put("network.https_port", cfg->https_port_);
	settings.put("network.http_enabled", cfg->http_enabled_);
	settings.put("network.https_enabled", cfg->https_enabled_);
	settings.put("network.https_endpoint", cfg->https_enabled_ ? cfg->HttpsAddress() : "Disabled");
	settings.put("network.rtsp_port", cfg->rtsp_port_);
	settings.put("network.advertised_ipv4", cfg->advertised_ipv4_);
	settings.put("network.advertised_web_scheme", cfg->advertised_web_scheme_);
	settings.put("network.service_endpoint", cfg->HttpAddress());
	settings.put("network.http_endpoint", cfg->http_enabled_ ? cfg->PlainHttpAddress() : "Disabled");
	settings.put("network.rtsp_endpoint", cfg->RtspAddress());
	settings.put("network.rtp_port_min", cfg->rtp_port_min_);
	settings.put("network.rtp_port_max", cfg->rtp_port_max_);
	settings.put("network.http_port_forwarding", cfg->enabled_http_port_forwarding);
	settings.put("network.rtsp_port_forwarding", cfg->enabled_rtsp_port_forwarding);
	settings.put("discovery.enabled", discovery->get<bool>("enabled", true));
	std::string interface = discovery->get<std::string>("interface_ipv4", "");
	if (const char* value = std::getenv("ONVIF_DISCOVERY_INTERFACE_IPV4"))
		interface = value;
	settings.put("discovery.interface_ipv4", interface.empty() ? "System default" : interface);
	settings.put("discovery.multicast_endpoint", "239.255.255.250:3702");
	settings.put("events.pullpoint_endpoint",
							 cfg->PullPointAddress(events->get<unsigned short>("PullPoint.Port", 5550),
																		 events->get<bool>("PullPoint.UseHttpServerPort", true)));
	settings.put("events.pullpoint_timeout_seconds", event::MaxPullMessagesTimeout.count());
	settings.put("media.metadata_enabled", cfg->rtsp_metadata_enabled_);
	settings.put("media.file_streaming_enabled", !cfg->rtsp_streaming_file_.empty());
	settings.put("simulation.network_delay_ms", cfg->network_delay_simulation_);
	const auto device = server.DeviceService()->Configs();
	for (const auto* key : {"Manufacturer", "Model", "FirmwareVersion", "SerialNumber", "HardwareId"})
		settings.put(std::string("device.") + key,
								 device->get<std::string>(std::string("GetDeviceInformation.") + key, ""));
	Tree services;
	for (const auto& [_, service] : device->get_child("GetServices"))
	{
		Tree entry;
		entry.put("namespace", service.get<std::string>("namespace"));
		entry.put("endpoint", cfg->HttpAddress() + service.get<std::string>("XAddr"));
		entry.put("advertised", service.get<bool>("Enabled", true));
		services.push_back({"", entry});
	}
	settings.put_child("services", services);
	return settings;
}

Tree Profiles(const Tree& profiles, const utility::media::ChannelTopology* topology)
{
	Tree result;
	std::map<std::string, std::string> channelNames;
	if (topology)
		for (const auto& [_, channel] : topology->Channels())
			channelNames.emplace(channel.get<std::string>("token"), channel.get<std::string>("name"));
	if (auto list = profiles.get_child_optional("MediaProfiles"))
		for (const auto& [_, profile] : *list)
		{
			Tree item;
			for (const auto* key : {"token", "Name", "fixed", "VideoSource", "VideoEncoder", "AudioSource", "AudioEncoder",
															"Metadata", "Analytics", "PTZ", "channel"})
				item.put(key, profile.get<std::string>(key, ""));
			if (auto channel = channelNames.find(item.get<std::string>("channel")); channel != channelNames.end())
				item.put("channel_name", channel->second);
			result.push_back({"", item});
		}
	return result;
}

std::string JournalPage(const SystemJournal& journal, const Request& request)
{
	if (request->query_string.size() > 2048)
		throw std::invalid_argument("Query is too long");
	std::uint64_t after = 0, limit = 100;
	SystemJournal::Filter filter;
	auto number = [](const std::string& text) {
		std::uint64_t value = 0;
		auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
		if (error != std::errc{} || end != text.data() + text.size() || text.empty())
			throw std::invalid_argument("Invalid journal cursor or limit");
		return value;
	};
	const auto query = request->parse_query_string();
	for (const auto& [key, value] : query)
	{
		if (query.count(key) != 1)
			throw std::invalid_argument("Duplicate parameter");
		if (key == "after")
			after = number(value);
		else if (key == "limit")
			limit = number(value);
		else if (key == "category" && (value.empty() || value == "system" || value == "client" || value == "detector"))
			filter.category = value;
		else if (key == "level" && (value.empty() || value == "info" || value == "warn" || value == "error"))
			filter.level = value;
		else if (key == "q" && value.size() <= 256)
			filter.text = value;
		else
			throw std::invalid_argument("Invalid journal filter");
	}
	if (!limit || limit > 200)
		throw std::invalid_argument("Invalid journal limit");
	const auto batch = journal.Read(after, static_cast<std::size_t>(limit), filter);
	std::string result = "{\"instance_id\":\"" + journal.Instance() + "\",\"cursor\":" + std::to_string(batch.cursor) +
											 ",\"dropped\":" + std::to_string(batch.dropped) +
											 ",\"has_more\":" + (batch.more ? "true" : "false") +
											 ",\"reset\":" + (batch.reset ? "true" : "false") + ",\"entries\":[";
	bool first = true;
	for (const auto& entry : batch.entries)
	{
		Tree fields;
		fields.put("time", entry.time);
		fields.put("level", entry.level);
		fields.put("category", entry.category);
		fields.put("source", entry.source);
		fields.put("message", entry.message);
		if (!first)
			result += ',';
		first = false;
		result += "{\"id\":" + std::to_string(entry.id) + "," + Encode(fields).substr(1);
	}
	return result + "]}";
}

bool SameOrigin(const Request& request, const std::string& action = "reboot")
{
	// A custom header prevents cross-site HTML forms from triggering a reboot.
	const auto marker = request->header.find("X-ONVIF-Admin");
	if (marker == request->header.end() || marker->second != action)
		return false;
	const auto site = request->header.find("Sec-Fetch-Site");
	if (site != request->header.end() && site->second != "same-origin" && site->second != "none")
		return false;
	const auto origin = request->header.find("Origin");
	if (origin == request->header.end())
		return true;
	const auto host = request->header.find("Host");
	return host != request->header.end() &&
				 (origin->second == "http://" + host->second || origin->second == "https://" + host->second);
}
std::string SessionToken(const Request& request)
{
	if (request->header.count("Cookie") != 1)
		return {};
	std::string_view cookies = request->header.find("Cookie")->second;
	std::string token;
	while (!cookies.empty())
	{
		const auto end = cookies.find(';');
		auto item = cookies.substr(0, end);
		while (!item.empty() && item.front() == ' ')
			item.remove_prefix(1);
		if (item.starts_with("onvif_admin_session="))
		{
			if (!token.empty())
				return {};
			token = item.substr(20);
			if (token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string::npos)
				return {};
		}
		if (end == std::string_view::npos)
			break;
		cookies.remove_prefix(end + 1);
	}
	return token;
}
void SessionResponse(const Response& response, const Request& request, const std::string& token)
{
	auto headers = Headers("application/json; charset=utf-8");
	headers.emplace("Set-Cookie", "onvif_admin_session=" + token + "; Path=/admin; HttpOnly; SameSite=Strict; Max-Age=" +
																		(token.empty() ? "0" : "28800") + std::string(HttpServer::IsSecure(request) ? "; Secure" : ""));
	response->write(Status::success_ok, "{\"status\":\"ok\"}", headers);
}

} // namespace

void RegisterAdminUi(IOnvifServer& server)
{
	const auto http = server.GetHttpServer();
	const auto cfg = server.GetServerConfigs();
	const auto logger = server.Logger();
	const auto settings = Settings(server);
	const auto authentication = std::make_shared<WebAuthentication>(cfg->system_users_);
	const auto manager = server.MediaProfilesManager();
	const auto started = std::chrono::steady_clock::now();
	const auto instance = boost::uuids::to_string(boost::uuids::random_generator()());
	const auto status_body = [settings, manager, cfg, started, instance] {
		const auto& snapshot = settings;
		// Profile mutations and this handler execute on the same HTTP event loop.
		const auto profile_list = Profiles(*manager->SharedConfigs(), manager->Topology());
		const auto uptime =
				std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
		return "{\"status\":\"running\",\"instance_id\":\"" + instance + "\",\"pid\":" + std::to_string(getpid()) +
					 ",\"uptime_seconds\":" + std::to_string(uptime) +
					 ",\"reboot_available\":" + (cfg->reboot ? "true" : "false") +
					 ",\"reboot_pending\":" + (cfg->reboot_pending->load() ? "true" : "false") +
					 ",\"profiles\":" + EncodeArray(profile_list) + ",\"settings\":" + Encode(snapshot) + "}";
	};
	http->resource["^/admin$"]["GET"] = [](Response response, Request) {
		auto headers = Headers("text/plain; charset=utf-8");
		headers.emplace("Location", "/admin/");
		response->write(Status::redirection_found, "", headers);
	};
	const auto asset = [http](const std::string& path, std::string_view contents, const std::string& type) {
		http->resource[path]["GET"] = [contents, type](Response response, Request) {
			response->write(Status::success_ok, std::string(contents), Headers(type));
		};
	};
	for (const auto& page : Pages)
		http->resource["^" + std::string(page.path) + "$"]["GET"] =
				[html = RenderPage(page), cfg](Response response, Request request) {
					cfg->journal->Client("WebUI", request->remote_endpoint().address().to_string(), "administrator");
					response->write(Status::success_ok, html, Headers("text/html; charset=utf-8"));
				};
	asset(R"(^/admin/app\.css$)", admin_assets::Css, "text/css; charset=utf-8");
	asset(R"(^/admin/app\.js$)", admin_assets::Js, "text/javascript; charset=utf-8");
	asset(R"(^/admin/journal\.js$)", admin_assets::Journal, "text/javascript; charset=utf-8");
	asset(R"(^/admin/detectors\.js$)", admin_assets::Detectors, "text/javascript; charset=utf-8");
	asset(R"(^/admin/configuration\.js$)", admin_assets::Configuration, "text/javascript; charset=utf-8");
	asset(R"(^/admin/osd\.js$)", admin_assets::Osd, "text/javascript; charset=utf-8");
	asset(R"(^/admin/ptz\.js$)", admin_assets::Ptz, "text/javascript; charset=utf-8");
	asset(R"(^/admin/io\.js$)", admin_assets::Io, "text/javascript; charset=utf-8");
	asset(R"(^/admin/users\.js$)", admin_assets::Users, "text/javascript; charset=utf-8");
	asset("^/admin/login/?$", admin_assets::Login, "text/html; charset=utf-8");
	asset(R"(^/admin/login\.js$)", admin_assets::LoginJs, "text/javascript; charset=utf-8");
	asset(R"(^/admin/session\.js$)", admin_assets::SessionJs, "text/javascript; charset=utf-8");
	http->resource[R"(^/admin/navigation\.js$)"]["GET"] =
			[script = RenderNavigationScript()](Response response, Request) {
				response->write(Status::success_ok, script, Headers("text/javascript; charset=utf-8"));
			};
	http->resource["^/admin/api/login$"]["POST"] = [authentication](Response response, Request request) {
		if (!SameOrigin(request, "login"))
		{
			Json(response, Status::client_error_forbidden, R"({"error":"Same-origin admin request required"})");
			return;
		}
		const auto type = request->header.find("Content-Type");
		if (type == request->header.end() || type->second != "application/json")
		{
			Json(response, Status::client_error_unsupported_media_type, R"({"error":"Expected application/json"})");
			return;
		}
		Tree credentials;
		try
		{
			const auto body = request->content.string();
			if (body.size() > 4096)
				throw std::invalid_argument("Login request is too large");
			std::istringstream input(body);
			boost::property_tree::read_json(input, credentials);
			if (credentials.size() != 2 || !credentials.get_child("login").empty() ||
					!credentials.get_child("password").empty())
				throw std::invalid_argument("Invalid credentials document");
		}
		catch (const std::exception&)
		{
			Json(response, Status::client_error_bad_request, R"({"error":"Invalid login request"})");
			return;
		}
		try
		{
			const auto token =
					authentication->Login(credentials.get<std::string>("login"), credentials.get<std::string>("password"));
			if (token.empty())
				Json(response, Status::client_error_unauthorized, R"({"error":"Invalid administrator credentials"})");
			else
			{
				authentication->Logout(SessionToken(request));
				SessionResponse(response, request, token);
			}
		}
		catch (const std::exception&)
		{
			Json(response, Status::server_error_service_unavailable, R"({"error":"Sign-in unavailable"})");
		}
	};
	http->resource["^/admin/api/logout$"]["POST"] = [authentication](Response response, Request request) {
		if (!SameOrigin(request, "logout"))
		{
			Json(response, Status::client_error_forbidden, R"({"error":"Same-origin admin request required"})");
			return;
		}
		authentication->Logout(SessionToken(request));
		SessionResponse(response, request, "");
	};
	http->resource["^/admin/api/recordings$"]["GET"] = [&server, cfg](Response response, Request) {
		Tree channels;
		std::string jobs = "[";
		if (const auto* topology = server.MediaProfilesManager()->Topology())
			for (const auto& [_, channel] : topology->Channels())
			{
				Tree item, streams;
				const auto token = channel.get<std::string>("token");
				item.put("token", token);
				item.put("name", channel.get<std::string>("name"));
				for (const auto& [key, profile] : server.ProfilesConfig()->get_child("MediaProfiles"))
				{
					const auto profileToken = profile.get<std::string>("token");
					if (!server.RecordingProfileAvailable(token, profileToken))
						continue;
					Tree stream;
					stream.put("token", profileToken);
					stream.put("name", profile.get<std::string>("Name"));
					streams.push_back({"", stream});
				}
				item.put_child("profiles", streams);
				channels.push_back({"", item});
			}
		if (cfg->archive)
		{
			const auto snapshot = cfg->archive->Read();
			for (const auto& entry : snapshot.entries)
			{
				if (entry.source.channel.empty())
					continue;
				Tree job, coverage;
				job.put("channel", entry.source.channel);
				job.put("name", entry.source.name);
				job.put("profile", entry.source.profile);
				job.put("recording", entry.token);
				job.put("job", entry.jobToken);
				job.put("mode", entry.active ? "Active" : "Idle");
				job.put("state", RecordingTransferName(entry.channelState));
				const auto& settings = entry.recordingTemplate;
				const bool randomized = settings.kind == RecordingArchive::Template::Kind::Randomized;
				job.put("template.kind", randomized ? "randomized" : "continuous");
				if (randomized)
				{
					job.put("template.recordingMin", settings.recordingMin.count());
					job.put("template.recordingMax", settings.recordingMax.count());
					job.put("template.gapMin", settings.gapMin.count());
					job.put("template.gapMax", settings.gapMax.count());
				}
				for (const auto& span : snapshot.Coverage(entry))
				{
					Tree interval;
					interval.put("start", RecordingUtc(span.start));
					interval.put("end", RecordingUtc(span.end));
					coverage.push_back({"", interval});
				}
				if (jobs.size() > 1)
					jobs += ',';
				auto object = Encode(job);
				object.resize(object.rfind('}'));
				jobs += object + ",\"coverage\":" + EncodeArray(coverage) + "}";
			}
		}
		Json(response, Status::success_ok, "{\"channels\":" + EncodeArray(channels) + ",\"jobs\":" + jobs + "]}");
	};
	http->resource["^/admin/api/recordings$"]["POST"] = [&server, cfg](Response response, Request request) {
		if (!SameOrigin(request, "recordings"))
		{
			Json(response, Status::client_error_forbidden, R"({"error":"Same-origin admin request required"})");
			return;
		}
		if (!cfg->archive)
		{
			Json(response, Status::server_error_service_unavailable, R"({"error":"Recording archive is unavailable"})");
			return;
		}
		try
		{
			Tree command;
			boost::property_tree::read_json(request->content, command);
			const auto action = command.get<std::string>("action");
			if (action == "start")
			{
				auto source = server.RecordingSource(command.get<std::string>("channel"),
													 command.get<std::string>("profile"));
				if (!source)
					throw std::invalid_argument("Select an available media profile for this channel");
				cfg->archive->Start(std::move(*source));
			}
			else if (action == "stop")
				cfg->archive->Stop(command.get<std::string>("channel"));
			else if (action == "clear")
				cfg->archive->Clear(command.get<std::string>("channel"));
			else if (action == "fill")
				FillRecordings(server, *cfg->archive, command);
			else
				throw std::invalid_argument("Unknown recording action");
			Json(response, Status::success_ok, R"({"status":"saved"})");
		}
		catch (const std::system_error&)
		{
			Json(response, Status::server_error_insufficient_storage, R"({"error":"Could not save the recording archive"})");
		}
		catch (const std::exception& error)
		{
			Tree result;
			result.put("error", error.what());
			Json(response, Status::client_error_bad_request, Encode(result));
		}
	};

	auto configuration_ui = std::make_shared<ConfigurationUi>(server);
	auto readConfiguration = [configuration_ui](bool live, Response response) {
		try
		{
			Json(response, Status::success_ok, live ? configuration_ui->ReadLiveAudio() : configuration_ui->Read());
		}
		catch (const std::exception&)
		{
			Json(response, Status::server_error_internal_server_error,
					 R"({"error":"ConfigurationUnavailable","message":"Configuration files could not be read"})");
		}
	};
	auto changeConfiguration = [configuration_ui](bool live, Response response, Request request) {
		if (!SameOrigin(request, live ? "live-audio" : "configuration"))
		{
			Json(response, Status::client_error_forbidden, R"({"error":"Same-origin admin request required"})");
			return;
		}
		auto type = request->header.find("Content-Type");
		if (type == request->header.end() || type->second != "application/json")
		{
			Json(response, Status::client_error_unsupported_media_type, R"({"error":"Expected application/json"})");
			return;
		}
		try
		{
			const auto body = request->content.string();
			if (body.size() > 1024 * 1024) throw std::invalid_argument("Configuration is too large");
			Tree command;
			std::istringstream input(body);
			boost::property_tree::read_json(input, command);
			Json(response, Status::success_ok, live ? configuration_ui->ChangeLiveAudio(command) : configuration_ui->Change(command));
		}
		catch (const utility::ConfigValidationError& error)
		{
			Tree result;
			result.put("error", error.unavailable ? "ValidationUnavailable" : "ConfigValidationFailed");
			result.put("message", "Configuration was not saved");
			result.put_child("validation_errors", error.issues);
			Json(response, error.unavailable ? Status::server_error_service_unavailable : Status::client_error_unprocessable_entity, Encode(result));
		}
		catch (const std::system_error&)
		{
			Json(response, Status::server_error_insufficient_storage,
				R"({"error":"ConfigurationWriteFailed","message":"Configuration was not saved. Check that the configuration directory is writable and the mount is not read-only; also check disk space."})");
		}
		catch (const utility::RuleFault& error)
		{
			Tree result;
			result.put("error", error.detail);
			result.put("message", error.detail == "LastAdministrator"
													? "Keep at least one enabled administrator account."
													: error.detail == "SettingsChanged"
															? "Settings changed in another client or on disk. Reload before saving."
															: error.detail);
			Json(response, error.receiver ? Status::client_error_conflict : Status::client_error_bad_request, Encode(result));
		}
		catch (const std::exception& error)
		{
			Tree result;
			result.put("error", "InvalidConfiguration");
			// Do not echo arbitrary input values, paths or account credentials.
			result.put("message", live ? "Live audio was not saved. Check the profile, encoder and bitrate."
					: "Configuration was not saved. Check profile references, compatible source bindings, fixed profiles and metadata filters.");
			Json(response, Status::client_error_bad_request, Encode(result));
		}
	};
	for (const auto* path : {"^/admin/api/configuration$", "^/admin/api/live-audio$"})
	{
		const bool live = std::string_view(path).ends_with("live-audio$");
		http->resource[path]["GET"] = [readConfiguration, live](Response response, Request) {
			readConfiguration(live, response);
		};
		http->resource[path]["POST"] = [changeConfiguration, live](Response response, Request request) {
			changeConfiguration(live, response, request);
		};
	}

	auto detector_ui = std::make_shared<DetectorUi>(server);
	http->resource["^/admin/api/detectors$"]["GET"] = [detector_ui](Response response, Request) {
		try
		{
			Json(response, Status::success_ok, detector_ui->Read());
		}
		catch (const std::exception&)
		{
			Json(response, Status::server_error_internal_server_error, "{\"error\":\"Detector settings unavailable\"}");
		}
	};
	http->resource["^/admin/api/detectors$"]["POST"] = [detector_ui](Response response, Request request) {
		if (!SameOrigin(request, "detectors"))
		{
			Json(response, Status::client_error_forbidden, "{\"error\":\"Same-origin admin request required\"}");
			return;
		}
		auto type = request->header.find("Content-Type");
		if (type == request->header.end() || type->second != "application/json")
		{
			Json(response, Status::client_error_unsupported_media_type, "{\"error\":\"Expected application/json\"}");
			return;
		}
		try
		{
			const auto body = request->content.string();
			if (body.size() > 32768)
				throw std::invalid_argument("Request too large");
			Tree command;
			std::istringstream input(body);
			boost::property_tree::read_json(input, command);
			detector_ui->Change(command, body);
			Json(response, Status::success_ok, "{\"status\":\"updated\"}");
		}
		catch (const utility::ConfigValidationError& e)
		{
			Tree error;
			error.put("error", e.unavailable ? "ValidationUnavailable" : "ConfigValidationFailed");
			error.put("message", "Configuration was not saved");
			error.put_child("validation_errors", e.issues);
			Json(response, e.unavailable ? Status::server_error_service_unavailable : Status::client_error_unprocessable_entity, Encode(error));
		}
		catch (const std::system_error&)
		{
			Json(response, Status::server_error_insufficient_storage,
				R"({"error":"ConfigurationWriteFailed","message":"Configuration was not saved. Check directory write permissions, read-only mounts and free disk space."})");
		}
		catch (const utility::RuleFault& e)
		{
			Tree error;
			error.put("error", e.detail);
			Json(response, e.receiver ? Status::client_error_conflict : Status::client_error_bad_request, Encode(error));
		}
		catch (const std::exception&)
		{
			Json(response, Status::client_error_bad_request, "{\"error\":\"Invalid detector settings\"}");
		}
	};
	http->resource["^/admin/api/journal$"]["GET"] = [journal = cfg->journal](Response response, Request request) {
		try
		{
			Json(response, Status::success_ok, JournalPage(*journal, request));
		}
		catch (const std::invalid_argument&)
		{
			Json(response, Status::client_error_bad_request, "{\"error\":\"Invalid journal query\"}");
		}
	};
	http->resource["^/admin/api/status$"]["GET"] = [status_body, logger](Response response, Request) {
		try
		{
			Json(response, Status::success_ok, status_body());
		}
		catch (const std::exception& e)
		{
			logger->Error(std::string("Admin status failed: ") + e.what());
			Json(response, Status::server_error_internal_server_error, "{\"error\":\"Status is unavailable\"}");
		}
	};
	http->resource["^/admin/api/reboot$"]["POST"] = [cfg, logger](Response response, Request request) {
		if (!SameOrigin(request))
		{
			Json(response, Status::client_error_forbidden, "{\"error\":\"A same-origin admin request is required\"}");
			return;
		}
		const auto content_type = request->header.find("Content-Type");
		if (content_type == request->header.end() || content_type->second != "application/json")
		{
			Json(response, Status::client_error_unsupported_media_type, "{\"error\":\"Expected application/json\"}");
			return;
		}
		try
		{
			const auto body = request->content.string();
			Tree confirmation;
			std::istringstream input(body);
			if (body.size() > 1024)
				throw std::runtime_error("Confirmation too large");
			boost::property_tree::read_json(input, confirmation);
			if (confirmation.size() != 1 || !confirmation.get<bool>("confirm", false))
				throw std::runtime_error("Confirmation required");
		}
		catch (const std::exception&)
		{
			Json(response, Status::client_error_bad_request, "{\"error\":\"Expected {\\\"confirm\\\":true}\"}");
			return;
		}
		if (!cfg->reboot)
		{
			Json(response, Status::server_error_service_unavailable, "{\"error\":\"Application reboot is unavailable\"}");
			return;
		}
		Json(response, Status::success_accepted, "{\"status\":\"rebooting\"}");
		RebootAfterResponse(response, cfg, logger);
	};
	for (const auto& [path, method] : {std::pair{"^/admin/api/reboot$", "GET"}, {"^/admin/api/status$", "POST"}})
		http->resource[path][method] = [method](Response response, Request) {
			auto headers = Headers("application/json; charset=utf-8");
			headers.emplace("Allow", std::string(method) == "GET" ? "POST" : "GET");
			response->write(Status::client_error_method_not_allowed, "{\"error\":\"Method not allowed\"}", headers);
		};
	const auto ioError = [](const Response& response, Status status, const char* message) {
		Tree body;
		body.put("error", message);
		Json(response, status, Encode(body));
	};
	const auto io = cfg->device_io;
	http->resource["^/admin/api/io$"]["GET"] = [io, ioError](Response response, Request) {
		if (!io)
			return ioError(response, Status::server_error_service_unavailable, "Device I/O is unavailable");
		Json(response, Status::success_ok, IoConfigurationJson(io->GetConfiguration()));
	};
	http->resource["^/admin/api/io/status$"]["GET"] = [io, ioError](Response response, Request) {
		if (!io)
			return ioError(response, Status::server_error_service_unavailable, "Device I/O is unavailable");
		Json(response, Status::success_ok, IoStatusJson(*io->GetSnapshot()));
	};
	http->resource["^/admin/api/io$"]["POST"] = [io, ioError](Response response, Request request) {
		if (!SameOrigin(request, "io"))
			return ioError(response, Status::client_error_forbidden, "Same-origin admin request required");
		if (!io)
			return ioError(response, Status::server_error_service_unavailable, "Device I/O is unavailable");
		const auto type = request->header.find("Content-Type");
		if (type == request->header.end() || type->second != "application/json")
			return ioError(response, Status::client_error_unsupported_media_type, "Expected application/json");
		try
		{
			const auto body = request->content.string();
			const auto first = body.find_first_not_of(" \t\n\r");
			if (first == std::string::npos || body[first] != '{')
				throw std::invalid_argument("Expected a JSON object");
			Tree command;
			std::istringstream input(body);
			boost::property_tree::read_json(input, command);
			const auto action = command.get<std::string>("action");
			if (action == "run-once")
			{
				if (!io->RunOnce(command.get<std::string>("token")))
					return ioError(response, Status::client_error_conflict, "This Digital Input is already active");
				return Json(response, Status::success_ok, IoStatusJson(*io->GetSnapshot()));
			}
			if (action == "set-relay-state")
			{
				const auto state = command.get<std::string>("state");
				if (state != "active" && state != "inactive")
					throw std::invalid_argument("Invalid relay logical state");
				io->SetRelayState(command.get<std::string>("token"), state == "active");
				return Json(response, Status::success_ok, IoStatusJson(*io->GetSnapshot()));
			}
			if (action != "save")
				throw std::invalid_argument("Unknown device I/O action");
			const auto& simulation = command.get_child("simulation");
			const auto edits = ReadIoRelayEdits(command);
			const auto result = io->Save(command.get<std::uint64_t>("revision"),
					command.get<std::size_t>("pendingInputs"), command.get<std::size_t>("pendingRelays"),
					{simulation.get<bool>("enabled"), simulation.get<bool>("automatic"),
							std::chrono::seconds(simulation.get<int>("interval"))}, edits.wiring,
					device_io::Controller::Clock::now(), edits.settings);
			Json(response, Status::success_ok, IoConfigurationJson(result));
		}
		catch (const device_io::Conflict&)
		{
			ioError(response, Status::client_error_conflict, "Settings changed since this draft was opened");
		}
		catch (const std::invalid_argument& failure)
		{
			ioError(response, Status::client_error_bad_request, failure.what());
		}
		catch (const boost::property_tree::ptree_error&)
		{
			ioError(response, Status::client_error_bad_request, "Invalid or incomplete device I/O settings");
		}
		catch (const std::system_error&)
		{
			ioError(response, Status::server_error_internal_server_error, "Could not save device I/O settings");
		}
	};

	const auto ptzRequest = [&server, cfg, manager](Response response, Request request, bool write) {
		const auto error = [&](Status status, std::string_view code, std::string_view message,
													 std::string_view field = {}) {
			Tree payload;
			payload.put("code", std::string(code));
			payload.put("error", std::string(message));
			if (!field.empty())
				payload.put("field", std::string(field));
			Json(response, status, Encode(payload));
		};
		if (write && !SameOrigin(request, "ptz"))
			return error(Status::client_error_forbidden, "origin", "Same-origin admin request required");
		if (!cfg->ptz_controller)
			return error(Status::server_error_service_unavailable, "unavailable", "PTZ is unavailable");
		try
		{
			const auto& nodes = server.PTZService()->Configs()->get_child("Nodes");
			auto& controller = *cfg->ptz_controller;
			if (write)
			{
				const auto type = request->header.find("Content-Type");
				if (type == request->header.end() || type->second != "application/json")
					return error(Status::client_error_unsupported_media_type, "content_type", "Expected application/json");
				if (request->content.size() > 32768)
					return error(Status::client_error_payload_too_large, "body_size", "PTZ requests are limited to 32 KiB");
				const auto body = request->content.string();
				const auto first = body.find_first_not_of(" \t\n\r");
				if (first == std::string::npos || body[first] != '{')
					return error(Status::client_error_bad_request, "json", "Expected a JSON object");
				Tree command;
				std::istringstream input(body);
				boost::property_tree::read_json(input, command);
				return Json(response, Status::success_ok, web::PtzCommand(*manager, nodes, controller, command));
			}
			if (request->query_string.empty())
				return Json(response, Status::success_ok, web::PtzCatalog(*manager, nodes));
			if (request->query_string.size() > 1024)
				throw web::PtzFieldError("profile", "Select a channel and profile");
			const auto query = request->parse_query_string();
			if (query.size() != 2 || query.count("channel") != 1 || query.count("profile") != 1)
				throw web::PtzFieldError("profile", "Select exactly one channel and profile");
			Json(response, Status::success_ok,
					 web::PtzStatus(*manager, nodes, controller, query.find("channel")->second, query.find("profile")->second));
		}
		catch (const boost::property_tree::json_parser_error&)
		{
			error(Status::client_error_bad_request, "json", "Expected a valid JSON object");
		}
		catch (const web::PtzFieldError& failure)
		{
			error(failure.field == "profile" ? Status::client_error_not_found : Status::client_error_bad_request,
						failure.field == "profile" ? "target" : "field", failure.what(), failure.field);
		}
		catch (const ptz::DefinitionConflict& failure)
		{
			error(Status::client_error_conflict, "conflict", failure.what());
		}
		catch (const ptz::SaveFault& failure)
		{
			error(Status::server_error_internal_server_error, "save", failure.what());
		}
		catch (const ptz::ControlFault& failure)
		{
			const auto conflict = failure.detail == "ter:ConfigurationConflict" || failure.detail == "ter:MovingPTZ" ||
														failure.detail == "ter:ActivationFailed";
			error(conflict ? Status::client_error_conflict : Status::client_error_bad_request, failure.detail, failure.what());
		}
		catch (const boost::property_tree::ptree_error&)
		{
			error(Status::client_error_bad_request, "field", "The PTZ request is missing a required field");
		}
	};
	http->resource["^/admin/api/ptz$"]["GET"] = [ptzRequest](Response response, Request request) {
		ptzRequest(response, request, false);
	};
	http->resource["^/admin/api/ptz$"]["POST"] = [ptzRequest](Response response, Request request) {
		ptzRequest(response, request, true);
	};

	const auto osdRequest = [catalog = cfg->osd, manager, logger](Response response, Request request, bool write) {
		const auto error = [&](Status status, std::string_view code, std::string_view message) {
			Tree body;
			body.put("code", std::string(code));
			body.put("error", std::string(message));
			Json(response, status, Encode(body));
		};
		if (!catalog)
			return error(Status::server_error_service_unavailable, "unavailable", "OSD is unavailable");
		if (write && !SameOrigin(request, "osd"))
			return error(Status::client_error_forbidden, "origin", "Same-origin admin request required");
		try
		{
			if (write)
			{
				const auto type = request->header.find("Content-Type");
				if (type == request->header.end() || type->second != "application/json")
					return error(Status::client_error_unsupported_media_type, "content_type", "Expected application/json");
				if (request->content.size() > 32768)
					return error(Status::client_error_payload_too_large, "body_size", "OSD requests are limited to 32 KiB");
				const auto body = request->content.string();
				const auto first = body.find_first_not_of(" \t\r\n");
				if (first == std::string::npos || body[first] != '{')
					return error(Status::client_error_bad_request, "json", "Expected a JSON object");
				std::istringstream input(body);
				Tree command;
				boost::property_tree::read_json(input, command);
				return Json(response, Status::success_ok, web::ChangeOsd(*manager, *catalog, command));
			}
			if (request->query_string.empty())
				return Json(response, Status::success_ok, web::ReadOsd(*manager, *catalog, {}));
			const auto query = request->parse_query_string();
			if (query.size() != 1 || query.count("source") != 1 || query.find("source")->second.empty())
				return error(Status::client_error_bad_request, "source", "Select one video source configuration");
			Json(response, Status::success_ok, web::ReadOsd(*manager, *catalog, query.find("source")->second));
		}
		catch (const osd::Error& failure)
		{
			switch (failure.fault)
			{
			case osd::Fault::NoConfig:
				return error(Status::client_error_not_found, "not_found", failure.what());
			case osd::Fault::MaxOSDs:
				return error(Status::client_error_conflict, "capacity", failure.what());
			case osd::Fault::Conflict:
				return error(Status::client_error_conflict, "conflict", failure.what());
			case osd::Fault::Persistence:
				return error(Status::server_error_insufficient_storage, "storage", failure.what());
			case osd::Fault::ConfigModify:
				return error(Status::client_error_unprocessable_entity, "settings", failure.what());
			}
		}
		catch (const boost::property_tree::ptree_error&)
		{
			error(Status::client_error_bad_request, "json", "Invalid JSON or missing OSD settings");
		}
		catch (const std::invalid_argument& failure)
		{
			error(Status::client_error_bad_request, "field", failure.what());
		}
		catch (const std::exception& failure)
		{
			logger->Error(std::string("OSD administration failed: ") + failure.what());
			error(Status::server_error_internal_server_error, "internal", "OSD settings are unavailable");
		}
	};
	http->resource["^/admin/api/osd$"]["GET"] = [osdRequest](Response response, Request request) {
		osdRequest(response, request, false);
	};
	http->resource["^/admin/api/osd$"]["POST"] = [osdRequest](Response response, Request request) {
		osdRequest(response, request, true);
	};

	// Wrap every registered administration handler, including write APIs and method errors.
	// Only the sign-in page/API and non-secret static assets are public.
	for (auto& [resource, methods] : http->resource)
	{
		const auto& path = resource.str;
		if (!path.starts_with("^/admin") || path == "^/admin$" || path == "^/admin/login/?$" ||
				path == "^/admin/api/login$" || path == R"(^/admin/navigation\.js$)" ||
				path == R"(^/admin/app\.css$)" || path == R"(^/admin/login\.js$)" || path == R"(^/admin/session\.js$)" ||
				path == R"(^/admin/app\.js$)" || path == R"(^/admin/journal\.js$)" ||
				path == R"(^/admin/detectors\.js$)" || path == R"(^/admin/configuration\.js$)")
			continue;
		for (auto& [method, handler] : methods)
			handler = [handler, authentication, api = path.starts_with("^/admin/api/")](Response response,
																																											 Request request) {
				if (authentication->Username(SessionToken(request)).empty())
				{
					if (api)
						Json(response, Status::client_error_unauthorized, R"({"error":"AuthenticationRequired"})");
					else
					{
						auto headers = Headers("text/plain; charset=utf-8");
						std::string login = "/admin/login";
						for (const auto& page : Pages)
							if (page.path == request->path && page.path != "/admin/")
							{
								login += "?page=";
								login += page.Id();
								break;
							}
						headers.emplace("Location", std::move(login));
						response->write(Status::redirection_found, "", headers);
					}
					return;
				}
				handler(response, request);
			};
	}
}
} // namespace osrv
