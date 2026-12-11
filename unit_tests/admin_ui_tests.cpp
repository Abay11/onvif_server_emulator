#include "../utility/DeviceIo.h"
#include "../Server.h"
#include "../Simple-Web-Server/client_http.hpp"
#include "../HttpServer.h"
#include "../include/LoggerFactories.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/ChannelTopology.h"
#include "../utility/ConfigValidation.h"
#include "../utility/MediaProfilesManager.h"
#include "../web/AdminUi.h"
#include "../web/WebAuthentication.h"
#include "../onvif_services/EventSource.h"
#include "../onvif_services/pullpoint/event_generators.h"
#include <atomic>
#include <boost/property_tree/json_parser.hpp>
#include <boost/test/unit_test.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <filesystem>
#include <future>
#include <thread>

namespace
{
namespace fs = std::filesystem;
using Tree = boost::property_tree::ptree;
using Headers = SimpleWeb::CaseInsensitiveMultimap;
struct TestServer : osrv::IOnvifServer
{
	TestServer(const std::string& path, std::function<void()> reboot, bool recordings)
			: IOnvifServer(path, std::shared_ptr<ILogger>(ConsoleLoggerFactory().GetLogger(ILogger::LVL_ERR)))
	{
		server_configs_ = osrv::read_server_configs(path + "/common.config");
		server_configs_->reboot = std::move(reboot);
		server_configs_->device_io = std::make_shared<osrv::device_io::Controller>(path);
		if (recordings)
		{
			MediaProfilesManager()->ActivateTopology(path + "/channels.config");
			profiles_config_ = MediaProfilesManager()->SharedConfigs();
			server_configs_->archive = std::make_shared<osrv::RecordingArchive>(path + "/recording_archive.json");
		}
	}
};
struct Endpoint
{
	std::string path =
			(fs::temp_directory_path() / ("onvif-admin-" + boost::uuids::to_string(boost::uuids::random_generator()())))
					.string();
	std::shared_ptr<TestServer> server;
	std::thread worker;
	std::unique_ptr<SimpleWeb::Client<SimpleWeb::HTTP>> client;
	std::atomic_uint reboots{0};
	std::string cookie;
	Endpoint(bool available = true, bool signed_in = true, bool recordings = false, bool ptz = false)
	{
		fs::copy("../../server_configs", path, fs::copy_options::recursive);
		Tree common;
		boost::property_tree::read_json(path + "/common.config", common);
		// Use a distinctive secret so accidental raw configuration exposure is visible.
		Tree users;
		boost::property_tree::read_json(path + "/users.config", users);
		users.get_child("users").front().second.put("password", "admin-secret-must-not-leak");
		if (!signed_in)
		{
			Tree other;
			other.put("login", "second-admin"); other.put("password", "second-secret");
			other.put("type", "administrator"); other.put("enabled", true);
			users.get_child("users").push_back({"", other});
			other.put("login", "disabled-admin"); other.put("enabled", false);
			users.get_child("users").push_back({"", other});
		}
		boost::property_tree::write_json(path + "/users.config", users);
		boost::property_tree::write_json(path + "/common.config", common);
		server = std::make_shared<TestServer>(path, available ? std::function<void()>([this] { ++reboots; })
																							: std::function<void()>{}, recordings);
		if (ptz)
		{
			const auto settings = path + "/ptz.config";
			Tree config;
			boost::property_tree::read_json(settings, config);
			config.erase("InitialState");
			boost::property_tree::write_json(settings, config);
			fs::remove(path + "/ptz_state.json");
			server->PTZService();
		}
		osrv::RegisterAdminUi(*server);
		auto http = server->GetHttpServer();
		http->config.address = "127.0.0.1";
		http->config.port = 0;
		std::promise<unsigned short> port;
		auto ready = port.get_future();
		worker =
				std::thread([http, &port] { http->start([&port](unsigned short assigned) { port.set_value(assigned); }); });
		client = std::make_unique<SimpleWeb::Client<SimpleWeb::HTTP>>("127.0.0.1:" + std::to_string(ready.get()));
		client->config.timeout = 5;
		if (signed_in)
		{
			auto response = client->request("POST", "/admin/api/login",
				R"({"login":"a","password":"admin-secret-must-not-leak"})",
				{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "login"}, {"Connection", "close"}});
			BOOST_CHECK_EQUAL(response->status_code, "200 OK");
			if (auto stored = response->header.find("Set-Cookie"); stored != response->header.end())
				cookie = stored->second.substr(0, stored->second.find(';'));
		}
	}
	~Endpoint()
	{
		server->GetHttpServer()->stop();
		if (worker.joinable())
			worker.join();
		fs::remove_all(path);
	}
	auto Request(const std::string& method, const std::string& target, const std::string& body = "", Headers headers = {})
	{
		headers.emplace("Connection", "close");
		if (!cookie.empty()) headers.emplace("Cookie", cookie);
		return client->request(method, target, body, headers);
	}
	Tree Status()
	{
		auto response = Request("GET", "/admin/api/status");
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		Tree tree;
		boost::property_tree::read_json(response->content, tree);
		return tree;
	}
};
const Headers RebootHeaders{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "reboot"}};
struct AdminPage
{
	const char* path;
	const char* section;
	const char* title;
};
constexpr AdminPage AdminPages[] = {
	{"/admin/", "overview", "Overview"},
	{"/admin/configuration", "configuration", "Configuration"},
	{"/admin/channels", "channels", "NVR Channels"},
	{"/admin/network", "network", "Network configuration"},
	{"/admin/users", "users", "Users &amp; authentication"},
	{"/admin/recordings", "recordings", "Recording Storage"},
	{"/admin/ptz", "ptz", "PTZ"},
	{"/admin/io", "io", "Input / Output"},
	{"/admin/detectors", "detectors", "Detectors"},
	{"/admin/journal", "journal", "Event journal"},
	{"/admin/system", "system", "System"},
};
} // namespace

BOOST_AUTO_TEST_SUITE(AdminUi)
BOOST_AUTO_TEST_CASE(each_admin_page_renders_only_its_own_section_and_marks_its_link)
{
	Endpoint endpoint;
	for (const auto& page : AdminPages)
	{
		BOOST_TEST_CONTEXT(page.path)
		{
			auto response = endpoint.Request("GET", page.path);
			BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
			for (const auto& [name, value] : Headers{{"Content-Type", "text/html; charset=utf-8"},
					 {"Cache-Control", "no-store"}, {"X-Content-Type-Options", "nosniff"}, {"X-Frame-Options", "DENY"},
					 {"Referrer-Policy", "no-referrer"}})
			{
				const auto header = response->header.find(name);
				BOOST_REQUIRE(header != response->header.end());
				BOOST_TEST(header->second == value);
			}
			BOOST_TEST(response->header.count("Content-Security-Policy") == 1u);
			const auto html = response->content.string();
			BOOST_TEST(html.find(std::string("<title>") + page.title + " · ONVIF Server Emulator</title>") !=
								 std::string::npos);
			const auto section = html.find("<section ");
			BOOST_CHECK_EQUAL(html.find("src=\"/admin/ptz.js\"") != std::string::npos, std::string_view(page.section) == "ptz");
			BOOST_REQUIRE(section != std::string::npos);
			BOOST_TEST(html.find(std::string("<section id=\"") + page.section + "\"", section) == section);
			BOOST_TEST(html.find("<section ", section + 1) == std::string::npos);
			BOOST_TEST(html.find("<h1 ", section) < html.find("</section>", section));
			const auto active = html.find("aria-current=\"page\"");
			BOOST_REQUIRE(active != std::string::npos);
			const auto link = std::string("href=\"") + page.path + "\" ";
			BOOST_TEST(html.substr(active - link.size(), link.size()) == link);
			BOOST_TEST(html.find("aria-current=\"page\"", active + 1) == std::string::npos);
		}
	}
}

BOOST_AUTO_TEST_CASE(device_io_administration_guards_and_revisions)
{
	Endpoint endpoint;
	const std::string path = "/admin/api/io";
	const Headers sameOrigin{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "io"}};
	const auto draft = std::string(R"({"action":"save","revision":"0","pendingInputs":0,"pendingRelays":2,)")
			+ R"("simulation":{"enabled":false,"automatic":true,"interval":5},"relays":[]})";
	const std::string activate = R"({"action":"set-relay-state","token":"relay_output0","state":"active"})";
	const auto cookie = std::exchange(endpoint.cookie, "");
	auto direct = endpoint.Request("GET", "/admin/io");
	BOOST_REQUIRE_EQUAL(direct->status_code, "302 Found");
	BOOST_CHECK_EQUAL(direct->header.find("Location")->second, "/admin/login?page=io");
	BOOST_CHECK_EQUAL(endpoint.Request("GET", path)->status_code, "401 Unauthorized");
	BOOST_CHECK_EQUAL(endpoint.Request("GET", path + "/status")->status_code, "401 Unauthorized");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, draft, sameOrigin)->status_code, "401 Unauthorized");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, activate, sameOrigin)->status_code, "401 Unauthorized");
	endpoint.cookie = cookie;

	BOOST_CHECK_EQUAL(endpoint.Request("GET", "/admin/io.js")->status_code, "200 OK");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, draft)->status_code, "403 Forbidden");
	auto crossOrigin = sameOrigin;
	crossOrigin.emplace("Origin", "https://other.invalid");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, draft, crossOrigin)->status_code, "403 Forbidden");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, activate, crossOrigin)->status_code, "403 Forbidden");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, draft, {{"X-ONVIF-Admin", "io"}})->status_code,
			"415 Unsupported Media Type");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, "[]", sameOrigin)->status_code, "400 Bad Request");
	auto response = endpoint.Request("POST", path, draft, sameOrigin);
	BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
	Tree saved;
	boost::property_tree::read_json(response->content, saved);
	BOOST_CHECK_EQUAL(saved.get<unsigned>("pendingInputs"), 0);
	BOOST_CHECK_EQUAL(saved.get<unsigned>("pendingRelays"), 2);
	BOOST_CHECK_EQUAL(saved.get_child("inputs").size(), 2);
	BOOST_REQUIRE_EQUAL(saved.get_child("relays").size(), 2);
	auto relay = saved.get_child("relays").begin();
	BOOST_CHECK_EQUAL((relay++)->second.get<std::string>("token"), "relay_output0");
	BOOST_CHECK_EQUAL(relay->second.get<std::string>("token"), "relay_output1");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, draft, sameOrigin)->status_code, "409 Conflict");
	auto status = endpoint.Request("GET", path + "/status");
	BOOST_REQUIRE_EQUAL(status->status_code, "200 OK");
	Tree state;
	boost::property_tree::read_json(status->content, state);
	BOOST_CHECK_EQUAL(state.get_child("inputs").size(), 2);
	BOOST_REQUIRE_EQUAL(state.get_child("relays").size(), 2);
	for (const auto& [_, output] : state.get_child("relays"))
	{
		BOOST_CHECK(!output.get<bool>("active"));
		BOOST_CHECK(!output.get<bool>("closed"));
	}
	BOOST_CHECK(!state.get_child_optional("revision"));

	const auto controller = endpoint.server->GetServerConfigs()->device_io;
	const auto command = [&](const std::string& body) { return endpoint.Request("POST", path, body, sameOrigin); };
	const auto settings = [](std::uint64_t revision, std::string_view token, std::string_view mode,
			std::string_view idle, std::string_view delay) {
		return std::string(R"({"action":"save","revision":)") + std::to_string(revision) +
				R"(,"pendingInputs":0,"pendingRelays":2,"simulation":{"enabled":false,"automatic":true,"interval":5},)"
				R"("relays":[{"token":")" + std::string(token) + R"(","inputs":["digital_input0"],"settings":{"mode":")" +
				std::string(mode) + R"(","idleState":")" + std::string(idle) + R"(","delayMilliseconds":)" +
				std::string(delay) + "}}]}";
	};
	BOOST_CHECK_EQUAL(command(settings(1, "unknown", "Monostable", "open", "1000"))->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(command(settings(1, "relay_output0", "Other", "open", "1000"))->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(command(settings(1, "relay_output0", "Monostable", "other", "1000"))->status_code, "400 Bad Request");
	for (const auto* delay : {"0", "-1", "120001", "1.5", "null"})
		BOOST_CHECK_EQUAL(command(settings(1, "relay_output0", "Monostable", "open", delay))->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(controller->GetConfiguration().revision, 1);
	BOOST_CHECK(controller->GetConfiguration().relays[0].inputs.empty());

	controller->SetRelaySettings("relay_output0", {osrv::device_io::RelayMode::Bistable, {}, true});
	BOOST_CHECK_EQUAL(command(settings(1, "relay_output0", "Monostable", "open", "1000"))->status_code, "409 Conflict");
	BOOST_CHECK(controller->GetSnapshot()->relays[0].closed);
	BOOST_REQUIRE_EQUAL(command(settings(2, "relay_output0", "Monostable", "open", "60000"))->status_code, "200 OK");
	BOOST_CHECK_EQUAL(command(R"({"action":"set-relay-state","token":"missing","state":"active"})")->status_code,
			"400 Bad Request");
	BOOST_CHECK_EQUAL(command(R"({"action":"set-relay-state","token":"relay_output0","state":"toggle"})")->status_code,
			"400 Bad Request");
	BOOST_REQUIRE_EQUAL(command(activate)->status_code, "200 OK");
	BOOST_CHECK(controller->GetSnapshot()->relays[0].active);
	BOOST_CHECK(controller->GetSnapshot()->inputs[0].active);
	BOOST_REQUIRE_EQUAL(command(R"({"action":"set-relay-state","token":"relay_output0","state":"inactive"})")->status_code,
			"200 OK");
	BOOST_CHECK(!controller->GetSnapshot()->relays[0].active);
	BOOST_CHECK(!controller->GetSnapshot()->inputs[0].active);
	BOOST_CHECK_EQUAL(controller->GetConfiguration().revision, 3);
	const auto restarted = osrv::device_io::Controller(endpoint.path).GetConfiguration();
	BOOST_CHECK(restarted.relays[0].settings.mode == osrv::device_io::RelayMode::Monostable);
	BOOST_CHECK_EQUAL(restarted.relays[0].settings.delay.count(), 60000);
}

BOOST_AUTO_TEST_CASE(ptz_administration_validates_selectors_and_preserves_committed_definitions)
{
	Endpoint endpoint(true, true, true, true);
	BOOST_CHECK_EQUAL(endpoint.Request("GET", "/admin/ptz.js")->status_code, "200 OK");
	const std::string path = "/admin/api/ptz";
	const auto selected = path + "?channel=Channel0&profile=ProfileToken0";
	const Headers headers{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "ptz"}};
	const std::string capture = R"({"action":"capture-preset","channel":"Channel0","profile":"ProfileToken0","name":"Origin"})";
	auto post = [&](const std::string& body) { return endpoint.Request("POST", path, body, headers); };
	auto presets = [&] {
		const auto response = endpoint.Request("GET", selected);
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		Tree state;
		boost::property_tree::read_json(response->content, state);
		return state.get_child("presets");
	};

	const auto cookie = std::exchange(endpoint.cookie, "");
	BOOST_CHECK_EQUAL(endpoint.Request("GET", path)->status_code, "401 Unauthorized");
	BOOST_CHECK_EQUAL(post(capture)->status_code, "401 Unauthorized");
	endpoint.cookie = cookie;
	BOOST_CHECK_EQUAL(endpoint.Request("GET", path)->status_code, "200 OK");
	BOOST_CHECK_EQUAL(endpoint.Request("GET", path + "?channel=Missing&profile=ProfileToken0")->status_code, "404 Not Found");
	BOOST_CHECK_EQUAL(endpoint.Request("GET", path + "?channel=Channel0&profile=Missing")->status_code, "404 Not Found");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, capture)->status_code, "403 Forbidden");
	auto crossOrigin = headers;
	crossOrigin.emplace("Origin", "https://other.example");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", path, capture, crossOrigin)->status_code, "403 Forbidden");
	BOOST_CHECK_EQUAL(post("{")->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(post("[]")->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(post(R"({"action":"capture-preset","channel":"Channel0","profile":"ProfileToken0","name":"\u0001"})")
												->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(post(R"({"action":"capture-preset","channel":"Missing","profile":"ProfileToken0","name":"Origin"})")
												->status_code, "404 Not Found");
	BOOST_CHECK_EQUAL(post(capture)->status_code, "200 OK");

	const auto saved = presets();
	BOOST_REQUIRE_EQUAL(saved.size(), 1);
	const auto token = saved.front().second.get<std::string>("token");
	const auto version = saved.front().second.get<std::string>("version");
	const auto update = [&](const std::string& expected) {
		return post(R"({"action":"update-preset","channel":"Channel0","profile":"ProfileToken0","name":"Changed","token":")" +
								token + R"(","version":")" + expected + R"("})");
	};
	BOOST_CHECK_EQUAL(update("stale")->status_code, "409 Conflict");
	const auto state = endpoint.path + "/ptz_state.json";
	fs::rename(state, state + ".saved");
	fs::create_directory(state);
	BOOST_CHECK_EQUAL(update(version)->status_code, "500 Internal Server Error");
	BOOST_CHECK_EQUAL(presets().front().second.get<std::string>("name"), "Origin");
	fs::remove(state);
	fs::rename(state + ".saved", state);
	BOOST_CHECK_EQUAL(update(version)->status_code, "200 OK");
	BOOST_CHECK_EQUAL(presets().front().second.get<std::string>("token"), token);
}

BOOST_AUTO_TEST_CASE(administration_requires_enabled_administrator_and_revokes_sessions)
{
	Endpoint endpoint(true, false);
	for (const auto& page : AdminPages)
	{
		auto response = endpoint.Request("GET", page.path);
		BOOST_TEST(response->status_code == "302 Found");
		const auto location = response->header.find("Location");
		BOOST_REQUIRE(location != response->header.end());
		const auto expected = std::string_view(page.section) == "overview" ? std::string("/admin/login") :
																																				std::string("/admin/login?page=") + page.section;
		BOOST_TEST(location->second == expected);
	}
	auto entry = endpoint.Request("GET", "/admin");
	BOOST_TEST(entry->status_code == "302 Found");
	BOOST_TEST(entry->header.find("Location")->second == "/admin/");
	BOOST_TEST(endpoint.Request("GET", "/admin/login")->content.string().find("autocomplete=\"current-password\"") != std::string::npos);
	for (const auto* path : {"/admin/api/status", "/admin/api/configuration", "/admin/api/detectors", "/admin/api/journal",
							 "/admin/api/recordings", "/admin/api/reboot"})
	{
		BOOST_TEST(endpoint.Request("GET", path)->status_code == "401 Unauthorized");
		if (std::string(path) != "/admin/api/journal")
			BOOST_TEST(endpoint.Request("POST", path, "{}")->status_code == "401 Unauthorized");
	}
	BOOST_TEST(endpoint.reboots == 0u);
	const Headers headers{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "login"}};
	for (const auto* body : {R"({"login":"a","password":"wrong"})", R"({"login":"o","password":"o1"})",
		R"({"login":"u","password":"u1"})", R"({"login":"disabled-admin","password":"second-secret"})"})
	{
		auto response = endpoint.Request("POST", "/admin/api/login", body, headers);
		BOOST_TEST(response->status_code == "401 Unauthorized");
		BOOST_TEST(response->header.count("Set-Cookie") == 0u);
	}
	BOOST_TEST(endpoint.Request("POST", "/admin/api/login", "{}", headers)->status_code == "400 Bad Request");
	auto crossSite = headers;
	crossSite.emplace("Origin", "http://untrusted.example");
	BOOST_TEST(endpoint.Request("POST", "/admin/api/login", R"({"login":"a","password":"admin-secret-must-not-leak"})", crossSite)->status_code == "403 Forbidden");
	std::string previous;
	for (const auto* body : {R"({"login":"a","password":"admin-secret-must-not-leak"})", R"({"login":"second-admin","password":"second-secret"})"})
	{
		auto response = endpoint.Request("POST", "/admin/api/login", body, headers);
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		const auto cookie = response->header.find("Set-Cookie")->second;
		BOOST_TEST(cookie.find("HttpOnly") != std::string::npos);
		BOOST_TEST(cookie.find("SameSite=Strict") != std::string::npos);
		BOOST_TEST(cookie.find("Path=/admin") != std::string::npos);
		endpoint.cookie = cookie.substr(0, cookie.find(';'));
		BOOST_TEST(endpoint.Request("GET", "/admin/api/status")->status_code == "200 OK");
		BOOST_TEST(endpoint.Request("GET", "/admin/")->status_code == "200 OK");
		if (!previous.empty())
			BOOST_TEST(endpoint.client->request("GET", "/admin/api/status", "", {{"Cookie", previous}})->status_code == "401 Unauthorized");
		previous = endpoint.cookie;
	}
	BOOST_TEST(endpoint.Request("POST", "/admin/api/logout")->status_code == "403 Forbidden");
	auto logout = endpoint.Request("POST", "/admin/api/logout", "", {{"X-ONVIF-Admin", "logout"}});
	BOOST_TEST(logout->status_code == "200 OK");
	BOOST_TEST(logout->header.find("Set-Cookie")->second.find("Max-Age=0") != std::string::npos);
	BOOST_TEST(endpoint.Request("GET", "/admin/api/status")->status_code == "401 Unauthorized");
	BOOST_TEST(endpoint.Request("GET", "/admin/system")->status_code == "302 Found");
}

BOOST_AUTO_TEST_CASE(recording_storage_edits_only_explicit_channels)
{
	Endpoint endpoint(true, true, true);
	constexpr auto route = "/admin/api/recordings";
	const Headers headers{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "recordings"}};
	const auto get = [&] {
		Tree result;
		auto response = endpoint.Request("GET", route);
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		boost::property_tree::read_json(response->content, result);
		return result;
	};
	const auto fill = [&](std::string_view selection, const Headers& requestHeaders) {
		return endpoint.Request("POST", route,
			R"({"action":"fill","start":"2020-01-01T00:00:00Z","end":"2020-01-01T00:00:42Z",)"
			R"("template":{"kind":"randomized","recordingMin":10,"recordingMax":10,"gapMin":5,"gapMax":5},"channels":)"
			+ std::string(selection) + "}", requestHeaders);
	};
	constexpr auto selected = R"([{"channel":"Channel0","profile":"ProfileToken0"}])";
	auto crossSite = headers;
	crossSite.emplace("Origin", "http://untrusted.example");
	BOOST_CHECK_EQUAL(fill(selected, crossSite)->status_code, "403 Forbidden");
	BOOST_CHECK_EQUAL(fill("[]", headers)->status_code, "400 Bad Request");
	BOOST_CHECK_EQUAL(fill(R"([{"channel":"absent","profile":"ProfileToken0"}])", headers)->status_code, "400 Bad Request");
	BOOST_CHECK(get().get_child("jobs").empty());
	const auto filled = fill(selected, headers);
	BOOST_REQUIRE_MESSAGE(filled->status_code == "200 OK", filled->status_code + " " + filled->content.string());
	auto first = get().get_child("jobs").front().second;
	BOOST_CHECK_EQUAL(first.get<std::string>("mode"), "Idle");
	BOOST_CHECK_EQUAL(first.get<std::string>("template.kind"), "randomized");
	BOOST_REQUIRE_EQUAL(first.get_child("coverage").size(), 3);
	BOOST_CHECK_EQUAL(first.get_child("coverage").front().second.get<std::string>("end"), "2020-01-01T00:00:10.000000Z");
	BOOST_CHECK_EQUAL(fill(R"([{"channel":"Channel0","profile":"ProfileToken1"}])", headers)->status_code, "400 Bad Request");

	const auto cfg = endpoint.server->GetServerConfigs();
	const auto source = endpoint.server->RecordingSource("Channel0", "ProfileToken0");
	BOOST_REQUIRE(source);
	auto archived = *source;
	archived.channel = "archived";
	cfg->archive->Fill({archived}, osrv::RecordingArchive::Time{std::chrono::seconds{1}},
						osrv::RecordingArchive::Time{std::chrono::seconds{2}}, {});
	const auto archivePath = endpoint.path + "/recording_archive.json";
	fs::rename(archivePath, archivePath + ".backup");
	fs::create_directory(archivePath);
	const auto batch = R"([{"channel":"Channel0"},{"channel":"archived"}])";
	BOOST_CHECK_EQUAL(fill(batch, headers)->status_code, "507 Insufficient Storage");
	BOOST_CHECK_EQUAL(get().get_child("jobs").back().second.get_child("coverage").size(), 1);
	fs::remove(archivePath);
	fs::rename(archivePath + ".backup", archivePath);
	BOOST_CHECK_EQUAL(endpoint.Request("POST", route, R"({"action":"clear","channel":"Channel0"})",
									  headers)->status_code, "200 OK");
	const auto jobs = get().get_child("jobs");
	BOOST_REQUIRE_EQUAL(jobs.size(), 2);
	BOOST_CHECK(jobs.front().second.get_child("coverage").empty());
	BOOST_CHECK_EQUAL(jobs.front().second.get<std::string>("job"), first.get<std::string>("job"));
	BOOST_CHECK_EQUAL(jobs.back().second.get_child("coverage").size(), 1);
	const auto token = first.get<std::string>("recording");
	cfg->archive->DeleteTrack(token, "Video");
	cfg->archive->DeleteJob(first.get<std::string>("job"));
	const auto detached = get().get_child("jobs").front().second;
	BOOST_CHECK_EQUAL(detached.get<std::string>("recording"), token);
	BOOST_CHECK(detached.get<std::string>("job").empty());
	BOOST_CHECK_EQUAL(endpoint.Request("POST", route,
		R"({"action":"start","channel":"Channel0","profile":"ProfileToken0"})", headers)->status_code, "200 OK");
	const auto reattached = get().get_child("jobs").front().second;
	BOOST_CHECK_NE(reattached.get<std::string>("job"), first.get<std::string>("job"));
	BOOST_CHECK_EQUAL(reattached.get<std::string>("mode"), "Active");
	BOOST_CHECK_EQUAL(endpoint.Request("POST", route, R"({"action":"stop","channel":"Channel0"})",
									  headers)->status_code, "200 OK");
	BOOST_CHECK_EQUAL(fill(selected, headers)->status_code, "200 OK");
	BOOST_CHECK(!cfg->archive->Recording(token)->tracks.contains("Video"));
	BOOST_CHECK_EQUAL(get().get_child("jobs").front().second.get<std::string>("state"), "Idle");
}

BOOST_AUTO_TEST_CASE(channel_topology_saves_validate_and_reject_stale_revisions)
{
	Endpoint endpoint;
	constexpr auto route = "/admin/api/configuration";
	const Headers headers{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "configuration"}};
	auto response = endpoint.Request("GET", route);
	BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
	Tree files;
	boost::property_tree::read_json(response->content, files);
	const auto& entries = files.get_child("files");
	const auto old = std::find_if(entries.begin(), entries.end(), [](const auto& entry) {
		return entry.second.template get<std::string>("name") == "channels.config";
	});
	BOOST_REQUIRE(old != entries.end());

	Tree command;
	command.put("file", "channels.config");
	command.put("revision", old->second.get<std::string>("revision"));
	auto submit = [&](const std::string& document) {
		command.put("document", document);
		std::ostringstream body;
		boost::property_tree::write_json(body, command, false);
		return endpoint.Request("POST", route, body.str(), headers);
	};
	BOOST_CHECK_EQUAL(submit(R"({"channels":[]})")->status_code, "422 Unprocessable Entity");
	Tree saved;
	boost::property_tree::read_json(endpoint.path + "/channels.config", saved);
	BOOST_REQUIRE_EQUAL(saved.get_child("channels").size(), 1);

	auto updated = saved;
	auto& channel = updated.get_child("channels").front().second;
	channel.put("name", "Lobby");
	channel.put("audioOutput.mode", "file");
	channel.put("audioOutput.directory", endpoint.path);
	channel.put("audioOutput.format", "invalid");
	BOOST_CHECK_EQUAL(submit(utility::media::ChannelConfigJson(updated))->status_code, "422 Unprocessable Entity");
	channel.put("audioOutput.format", "wav");
	channel.put("audioOutput.directory", endpoint.path + "/absent");
	BOOST_CHECK_EQUAL(submit(utility::media::ChannelConfigJson(updated))->status_code, "422 Unprocessable Entity");
	auto& modern = channel.get_child("media.VideoEncoder").front().second;
	auto& legacy = channel.get_child("media.VideoEncoderConfigurations").front().second;
	const auto activeQuality = endpoint.server->MediaProfilesManager()->ReaderWriter()->ConfigsTree()
			.get_child("VideoEncoder").front().second.get<double>("Quality");
	channel.put("audioOutput.directory", endpoint.path);
	modern.put("Quality", 7.5);
	BOOST_CHECK_EQUAL(submit(utility::media::ChannelConfigJson(updated))->status_code, "400 Bad Request");
	legacy.put("Quality", 7.5);
	modern.put("Encoding", "H264");
	BOOST_CHECK_EQUAL(submit(utility::media::ChannelConfigJson(updated))->status_code, "422 Unprocessable Entity");
	modern.put("Encoding", "JPEG");
	BOOST_CHECK_EQUAL(endpoint.server->MediaProfilesManager()->ReaderWriter()->ConfigsTree()
			.get_child("VideoEncoder").front().second.get<double>("Quality"), activeQuality);
	Tree afterInvalid;
	boost::property_tree::read_json(endpoint.path + "/channels.config", afterInvalid);
	BOOST_CHECK(afterInvalid == saved);

	channel.put("audioOutput.directory", endpoint.path);
	const auto& defaults = old->second.get_child("audio_output_defaults").front().second;
	for (const auto* type : {"AudioOutput", "AudioDecoder"})
	{
		Tree catalog;
		catalog.push_back({"", defaults.get_child(type)});
		channel.put_child(std::string("media.") + type, std::move(catalog));
	}
	auto& profile = channel.get_child("media.MediaProfiles").front().second;
	profile.put("AudioOutput", defaults.get<std::string>("AudioOutput.token"));
	profile.put("AudioDecoder", defaults.get<std::string>("AudioDecoder.token"));
	response = submit(utility::media::ChannelConfigJson(updated));
	BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
	Tree result;
	boost::property_tree::read_json(response->content, result);
	BOOST_CHECK(result.get<bool>("restart_required"));
	BOOST_CHECK_EQUAL(submit(old->second.get<std::string>("document"))->status_code, "409 Conflict");
	boost::property_tree::read_json(endpoint.path + "/channels.config", saved);
	BOOST_CHECK_EQUAL(saved.get_child("channels").front().second.get<std::string>("name"), "Lobby");
	const auto reloaded = utility::media::ChannelTopology::Load(endpoint.path + "/channels.config");
	const auto& reloadedChannel = reloaded.Channels().front().second;
	for (const auto* catalog : {"VideoEncoder", "VideoEncoderConfigurations"})
		BOOST_CHECK_EQUAL(reloaded.Media().get_child(catalog).front().second.get<double>("Quality"), 7.5);
	BOOST_CHECK_EQUAL(reloadedChannel.get<std::string>("audioOutput.format"), "wav");
	BOOST_CHECK_EQUAL(reloadedChannel.get<std::string>("audioOutput.directory"), endpoint.path);
	const auto& reloadedProfile = reloaded.Media().get_child("MediaProfiles").front().second;
	BOOST_CHECK_EQUAL(reloadedProfile.get<std::string>("AudioDecoder"), profile.get<std::string>("AudioDecoder"));
}

BOOST_AUTO_TEST_CASE(browser_sessions_expire_and_share_onvif_accounts)
{
	auto now = std::chrono::steady_clock::now();
	osrv::WebAuthentication sessions({{"admin-one", "secret-one", osrv::auth::USER_TYPE::ADMIN},
		{"admin-two", "secret-two", osrv::auth::USER_TYPE::ADMIN}, {"operator", "secret", osrv::auth::USER_TYPE::OPERATOR},
		{"disabled", "secret", osrv::auth::USER_TYPE::ADMIN, false}}, [&] { return now; });
	BOOST_TEST(sessions.Login("operator", "secret").empty());
	BOOST_TEST(sessions.Login("disabled", "secret").empty());
	BOOST_TEST(sessions.Login("admin-one", "wrong").empty());
	const auto one = sessions.Login("admin-one", "secret-one");
	const auto two = sessions.Login("admin-two", "secret-two");
	BOOST_REQUIRE(!one.empty()); BOOST_REQUIRE(!two.empty());
	BOOST_TEST(one != two);
	BOOST_TEST(sessions.Username(one) == "admin-one");
	BOOST_TEST(sessions.Username(two) == "admin-two");
	sessions.Logout(one);
	BOOST_TEST(sessions.Username(one).empty());
	BOOST_TEST(sessions.Username(two) == "admin-two");
	now += std::chrono::hours(9);
	BOOST_TEST(sessions.Username(two).empty());
	BOOST_TEST(!sessions.Login("admin-one", "secret-one").empty());
}

BOOST_AUTO_TEST_CASE(embedded_assets_and_status_are_served_without_exposing_credentials)
{
	Endpoint endpoint;
	auto redirect = endpoint.Request("GET", "/admin");
	BOOST_TEST(redirect->status_code == "302 Found");
	BOOST_TEST(redirect->header.find("Location")->second == "/admin/");
	for (const auto* asset : {"/admin/", "/admin/app.css", "/admin/app.js"})
	{
		auto response = endpoint.Request("GET", asset);
		BOOST_TEST(response->status_code == "200 OK");
		BOOST_TEST(response->content.size() > 100u);
		BOOST_TEST(response->header.find("Cache-Control")->second == "no-store");
		BOOST_TEST(response->header.find("X-Content-Type-Options")->second == "nosniff");
		BOOST_CHECK(response->header.find("Content-Security-Policy") != response->header.end());
	}
	auto response = endpoint.Request("GET", "/admin/api/status");
	const auto json = response->content.string();
	BOOST_TEST(json.find("admin-secret-must-not-leak") == std::string::npos);
	BOOST_TEST(json.find("password") == std::string::npos);
	BOOST_TEST(json.find("\"users\"") == std::string::npos);
	auto status = endpoint.Status();
	BOOST_TEST(status.get<std::string>("status") == "running");
	BOOST_TEST(status.get<unsigned>("pid") > 0u);
	BOOST_TEST(status.get<bool>("reboot_available"));
	BOOST_TEST(!status.get<bool>("reboot_pending"));
	BOOST_TEST(status.get<std::string>("settings.network.bind_ipv4") == "0.0.0.0");
	BOOST_TEST(status.get<std::string>("settings.network.http_endpoint") ==
						 endpoint.server->GetServerConfigs()->HttpAddress());
	BOOST_TEST(status.get_child("profiles").size() == 2u);
	const auto instance = status.get<std::string>("instance_id");
	BOOST_TEST(endpoint.Status().get<std::string>("instance_id") == instance);
	// Unapplied disk edits must not masquerade as active application settings.
	Tree common;
	boost::property_tree::read_json(endpoint.path + "/common.config", common);
	common.put("addresses.http_port", "19999");
	boost::property_tree::write_json(endpoint.path + "/common.config", common);
	BOOST_TEST(endpoint.Status().get<std::string>("settings.network.http_port") == "8080");
	// SOAP profile changes share this authoritative tree and must appear immediately.
	endpoint.server->MediaProfilesManager()
			->SharedConfigs()
			->get_child("MediaProfiles")
			.front()
			.second.put("Name", "Updated profile");
	BOOST_TEST(endpoint.Status().get_child("profiles").front().second.get<std::string>("Name") == "Updated profile");
}

BOOST_AUTO_TEST_CASE(reboot_requires_explicit_same_origin_post_and_sends_acknowledgement)
{
	Endpoint endpoint;
	BOOST_TEST(endpoint.Request("GET", "/admin/api/reboot")->status_code == "405 Method Not Allowed");
	BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}")->status_code == "403 Forbidden");
	auto headers = RebootHeaders;
	headers.emplace("Origin", "https://other.example");
	BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}", headers)->status_code ==
						 "403 Forbidden");
	headers = RebootHeaders;
	headers.emplace("Sec-Fetch-Site", "cross-site");
	BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}", headers)->status_code ==
						 "403 Forbidden");
	headers = {{"X-ONVIF-Admin", "reboot"}, {"Content-Type", "text/plain"}};
	BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}", headers)->status_code ==
						 "415 Unsupported Media Type");
	for (const auto* body : {"{}", "{\"confirm\":false}", "invalid", "{\"confirm\":true,\"extra\":1}"})
		BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", body, RebootHeaders)->status_code == "400 Bad Request");
	BOOST_TEST(endpoint.reboots.load() == 0u);
	auto response = endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}", RebootHeaders);
	BOOST_TEST(response->status_code == "202 Accepted");
	Tree json;
	boost::property_tree::read_json(response->content, json);
	BOOST_TEST(json.get<std::string>("status") == "rebooting");
	endpoint.Status();
	BOOST_TEST(endpoint.reboots.load() == 1u);
	// A pending SOAP reboot and a WebUI reboot share the same guard.
	endpoint.server->GetServerConfigs()->reboot_pending->store(true);
	BOOST_TEST(endpoint.Status().get<bool>("reboot_pending"));
	BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}", RebootHeaders)->status_code ==
						 "202 Accepted");
	endpoint.Status();
	BOOST_TEST(endpoint.reboots.load() == 1u);
	endpoint.server->GetServerConfigs()->reboot_pending->store(false);
}

BOOST_AUTO_TEST_CASE(reboot_unavailable_is_reported_without_a_false_acknowledgement)
{
	Endpoint endpoint(false);
	BOOST_TEST(!endpoint.Status().get<bool>("reboot_available"));
	BOOST_TEST(endpoint.Request("POST", "/admin/api/reboot", "{\"confirm\":true}", RebootHeaders)->status_code ==
						 "503 Service Unavailable");
	BOOST_TEST(endpoint.reboots.load() == 0u);
}
BOOST_AUTO_TEST_CASE(journal_http_filters_and_cursors_do_not_consume_history)
{
	Endpoint endpoint;
	auto journal = endpoint.server->GetServerConfigs()->journal;
	journal->Add("info", "system", "application", "Started");
	journal->Add("info", "detector", "Motion", "Rule=frontdoor State=true");
	journal->Add("warn", "client", "ONVIF", "Access rejected");
	auto response = endpoint.Request("GET", "/admin/api/journal?category=detector&q=FRONTDOOR&limit=1");
	BOOST_TEST(response->status_code == "200 OK");
	Tree result;
	boost::property_tree::read_json(response->content, result);
	BOOST_REQUIRE_EQUAL(result.get_child("entries").size(), 1u);
	BOOST_TEST(result.get_child("entries").front().second.get<std::string>("source") == "Motion");
	BOOST_TEST(result.get<unsigned>("cursor") == 2u);
	BOOST_TEST(result.get<bool>("has_more"));
	BOOST_TEST(journal->Read(0, 100, {}).entries.size() == 3u);
	for (const auto* query :
			 {"after=-1", "limit=0", "limit=201", "after=abc", "category=invalid", "level=debug", "limit=1&limit=2"})
		BOOST_TEST(endpoint.Request("GET", std::string("/admin/api/journal?") + query)->status_code == "400 Bad Request");
}

BOOST_AUTO_TEST_CASE(detector_catalog_and_rule_crud_use_the_shared_model)
{
	Endpoint endpoint;
	auto get = [&]() {
		auto response = endpoint.Request("GET", "/admin/api/detectors");
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		Tree result;
		boost::property_tree::read_json(response->content, result);
		return result;
	};
	auto post = [&](const Tree& command, const std::string& expected = "200 OK") {
		std::ostringstream json;
		boost::property_tree::write_json(json, command);
		auto response = endpoint.Request("POST", "/admin/api/detectors", json.str(),
																		 {{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "detectors"}});
		BOOST_REQUIRE_EQUAL(response->status_code, expected);
	};
	auto snapshot = get();
	BOOST_TEST(snapshot.get_child("simple").size() == 3u);
	BOOST_TEST(snapshot.get_child("families").size() == 6u);
	const auto cfg = snapshot.get_child("configurations").front().second;
	const auto token = cfg.get<std::string>("token");
	BOOST_TEST(cfg.get_child("templates").size() == 6u);
	// Every supported type can be created and removed from its canonical template.
	for (const auto& [_, initial] : cfg.get_child("templates"))
	{
		auto rule = initial;
		rule.put("Name", "UI test");
		Tree command;
		command.put("action", "create");
		command.put("configuration", token);
		command.put("name", "UI test");
		command.put_child("rule", rule);
		post(command);
		auto stored = get().get_child("configurations").front().second.get_child("rules").front().second;
		stored.erase("enabled");
		BOOST_TEST(stored.get<std::string>("Type") == rule.get<std::string>("Type"));
		command.put("action", "toggle");
		command.put("enabled", false);
		post(command);
		BOOST_TEST(!endpoint.server->GetServerConfigs()->detectors->RuleEnabled(token, "UI test"));
		command.put("action", "modify");
		command.put_child("previous", stored);
		command.put_child("rule", stored);
		post(command);
		auto stale = stored;
		stale.put("Name", "stale");
		command.put_child("previous", stale);
		post(command, "409 Conflict");
		command.put("action", "delete");
		command.put_child("previous", stored);
		post(command);
		BOOST_TEST(get().get_child("configurations").front().second.get_child("rules").empty());
		BOOST_TEST(endpoint.server->GetServerConfigs()->detectors->RuleEnabled(token, "UI test"));
	}
	Tree command;
	command.put("action", "detector");
	command.put("id", "MotionAlarm");
	command.put("enabled", true);
	post(command);
	BOOST_TEST(endpoint.server->GetServerConfigs()->detectors->Enabled("MotionAlarm"));
	BOOST_TEST(endpoint.Request("POST", "/admin/api/detectors", "{}")->status_code == "403 Forbidden");
}

BOOST_AUTO_TEST_CASE(schema_failure_reports_field_and_keeps_file_and_rule_model_unchanged)
{
	Endpoint endpoint;
	auto reader = endpoint.server->MediaProfilesManager()->ReaderWriter();
	std::ifstream original(endpoint.path + "/media_profiles.config");
	const std::string bytes((std::istreambuf_iterator<char>(original)), {});
	auto response = endpoint.Request("GET", "/admin/api/detectors");
	Tree catalog;
	boost::property_tree::read_json(response->content, catalog);
	const auto config = catalog.get_child("configurations").front().second;
	const auto rule = config.get_child("templates").front().second;
	// Simulate a previously loaded invalid setting outside the edited rule.
	// Validating just the request/rule would miss this configuration error.
	reader->ConfigsTree().get_child("VideoEncoder").front().second.put("Quality", "bad-number");
	Tree command;
	command.put("action", "create");
	command.put("configuration", config.get<std::string>("token"));
	command.put("name", rule.get<std::string>("Name"));
	command.put_child("rule", rule);
	std::ostringstream body;
	boost::property_tree::write_json(body, command);
	auto rejected = endpoint.Request("POST", "/admin/api/detectors", body.str(),
																	 {{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "detectors"}});
	BOOST_REQUIRE_EQUAL(rejected->status_code, "422 Unprocessable Entity");
	Tree error;
	boost::property_tree::read_json(rejected->content, error);
	BOOST_TEST(error.get<std::string>("error") == "ConfigValidationFailed");
	BOOST_REQUIRE(!error.get_child("validation_errors").empty());
	BOOST_TEST(error.get_child("validation_errors").front().second.get<std::string>("file") == "media_profiles.config");
	BOOST_TEST(error.get_child("validation_errors").front().second.get<std::string>("path").find("Quality") !=
						 std::string::npos);
	std::ifstream unchanged(endpoint.path + "/media_profiles.config");
	BOOST_TEST(std::string((std::istreambuf_iterator<char>(unchanged)), {}) == bytes);
	BOOST_TEST(reader->ConfigsTree().get_child("Analytics").front().second.get_child("rules").empty());
	BOOST_TEST(endpoint.server->Rules()->Snapshot().get_child("Analytics").front().second.get_child("rules").empty());
	for (const auto& entry : fs::directory_iterator(endpoint.path))
		BOOST_TEST(!entry.path().filename().string().starts_with("media_profiles.config."));
}


BOOST_AUTO_TEST_CASE(detector_settings_validate_before_persistence_and_apply_without_restart)
{
	Endpoint endpoint;
	auto configs = endpoint.server->GetServerConfigs();
	auto logger = std::shared_ptr<ILogger>(ConsoleLoggerFactory().GetLogger(ILogger::LVL_ERR));
	auto source = std::make_shared<osrv::event::EventSource>(*logger, configs->journal, configs->detectors);
	configs->event_source = source;
	auto generator = std::make_shared<osrv::event::MotionAlarmEventGenerator>("source", 3600,
		"tns1:VideoSource/MotionAlarm", source->GetIoContext(), *logger);
	source->AddGenerator(generator);
	source->ConfigureDetector("MotionAlarm", 3600, false, true);
	source->Run();
	auto post = [&](const std::string& body, const std::string& expected = "200 OK") {
		auto response = endpoint.Request("POST", "/admin/api/detectors", body,
			{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "detectors"}});
		BOOST_REQUIRE_EQUAL(response->status_code, expected);
		Tree result;
		boost::property_tree::read_json(response->content, result);
		return result;
	};
	auto bytes = [&]() {
		std::ifstream file(endpoint.path + "/event.config");
		return std::string((std::istreambuf_iterator<char>(file)), {});
	};
	const auto before = bytes();
	for (const auto* invalid : {"0", "-1", "2147483648", "\"invalid\""})
	{
		auto result = post(std::string(R"({"action":"settings","id":"MotionAlarm","settings":{"EventGenerationTimeout":)") +
			invalid + "}}", "422 Unprocessable Entity");
		BOOST_TEST(!result.get_child("validation_errors").empty());
		BOOST_TEST(bytes() == before);
	}
	post(R"({"action":"settings","id":"MotionAlarm","settings":{"Topic":"changed"}})", "400 Bad Request");
	BOOST_TEST(bytes() == before);
	post(R"({"action":"settings","id":"MotionAlarm","settings":{"Enabled":true,"AutoGenerateEvents":false,"EventGenerationTimeout":7}})");
	Tree saved;
	boost::property_tree::read_json(endpoint.path + "/event.config", saved);
	BOOST_TEST(saved.get<int>("MotionAlarm.EventGenerationTimeout") == 7);
	BOOST_TEST(!saved.get<bool>("MotionAlarm.AutoGenerateEvents"));
	BOOST_TEST(!saved.get_child("MotionAlarm").get_child_optional("GenerateEvents"));
	BOOST_TEST(configs->detectors->Enabled("MotionAlarm"));
	BOOST_TEST(!configs->detectors->Automatic("MotionAlarm"));
	auto client = source->Subscribe({}, false);
	post(R"({"action":"manual","id":"MotionAlarm"})");
	BOOST_TEST(client->Take(10).messages.size() == 1u);
	post(R"({"action":"settings","id":"MotionAlarm","settings":{"Enabled":false}})");
	post(R"({"action":"manual","id":"MotionAlarm"})", "409 Conflict");
	BOOST_TEST(client->Take(10).messages.empty());
	// The in-memory view and disk must agree after repeated partial settings saves.
	Tree view;
	auto response = endpoint.Request("GET", "/admin/api/detectors");
	boost::property_tree::read_json(response->content, view);
	for (const auto& [_, item] : view.get_child("simple"))
		if (item.get<std::string>("id") == "MotionAlarm")
		{
			BOOST_TEST(!item.get<bool>("settings.Enabled"));
			BOOST_TEST(!item.get<bool>("settings.AutoGenerateEvents"));
			BOOST_TEST(item.get<int>("settings.EventGenerationTimeout") == 7);
		}
	// An external file edit must not be overwritten by this server's cached view.
	saved.put("MotionAlarm.EventGenerationTimeout", 9);
	boost::property_tree::write_json(endpoint.path + "/event.config", saved);
	const auto external = bytes();
	post(R"({"action":"settings","id":"MotionAlarm","settings":{"Enabled":true}})", "409 Conflict");
	BOOST_TEST(bytes() == external);
	BOOST_TEST(!configs->detectors->Enabled("MotionAlarm"));

}


BOOST_AUTO_TEST_CASE(configuration_editor_validates_references_preserves_fixed_profiles_and_reports_restart)
{
	Endpoint endpoint;
	auto get = [&]() {
		auto response = endpoint.Request("GET", "/admin/api/configuration");
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		BOOST_TEST(response->content.string().find("admin-secret-must-not-leak") == std::string::npos);
		Tree result;
		boost::property_tree::read_json(response->content, result);
		return result;
	};
	auto entry = [](const Tree& view, const std::string& name) {
		for (const auto& [_, file] : view.get_child("files")) if (file.get<std::string>("name") == name) return file;
		throw std::runtime_error("Missing file");
	};
	auto post = [&](const Tree& command, const std::string& expected = "200 OK") {
		std::ostringstream body;
		boost::property_tree::write_json(body, command);
		auto response = endpoint.Request("POST", "/admin/api/configuration", body.str(),
			{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "configuration"}});
		BOOST_REQUIRE_EQUAL(response->status_code, expected);
		Tree result;
		boost::property_tree::read_json(response->content, result);
		return result;
	};
	auto view = get();
	BOOST_TEST(view.get_child("files").size() == 17u);
	Tree command;
	command.put("file", "media_profiles.config");
	command.put("revision", entry(view, "media_profiles.config").get<std::string>("revision"));
	auto candidate = endpoint.server->MediaProfilesManager()->ReaderWriter()->ConfigsTree();
	auto original = candidate;
	Tree profile;
	profile.put("token", "WebProfile"); profile.put("Name", "Web profile"); profile.put("fixed", false);
	profile.put("VideoSource", "VideoSrcConfigToken0"); profile.put("Metadata", "MetadataToken0");
	candidate.get_child("MediaProfiles").push_back({"", profile});
	command.put("document", utility::media::MediaConfigJson(candidate));
	BOOST_TEST(!post(command).get<bool>("restart_required"));
	BOOST_TEST(endpoint.server->MediaProfilesManager()->GetProfileByToken("WebProfile").get<std::string>("Metadata") == "MetadataToken0");
	post(command, "409 Conflict");
	command.put("revision", entry(get(), "media_profiles.config").get<std::string>("revision"));
	auto invalid = candidate;
	invalid.get_child("MediaProfiles").back().second.put("Metadata", "missing");
	command.put("document", utility::media::MediaConfigJson(invalid));
	post(command, "400 Bad Request");
	invalid = candidate;
	invalid.get_child("MediaProfiles").pop_front();
	command.put("document", utility::media::MediaConfigJson(invalid));
	post(command, "400 Bad Request");
	invalid = candidate;
	invalid.get_child("MediaProfiles").back().second.erase("VideoSource");
	command.put("document", utility::media::MediaConfigJson(invalid));
	post(command, "400 Bad Request");
	invalid = candidate;
	invalid.get_child("Metadata").front().second.put("Name", "");
	command.put("document", utility::media::MediaConfigJson(invalid));
	post(command, "422 Unprocessable Entity");
	candidate.get_child("Metadata").front().second.put("Events", false);
	candidate.get_child("Metadata").front().second.put_child("Filters", Tree{});
	command.put("document", utility::media::MediaConfigJson(candidate));
	BOOST_TEST(!post(command).get<bool>("restart_required"));
	// Later native ONVIF mutations must preserve an empty Filters array.
	endpoint.server->MediaProfilesManager()->Create("Native profile after WebUI save");
	command.put("revision", entry(get(), "media_profiles.config").get<std::string>("revision"));
	candidate = endpoint.server->MediaProfilesManager()->ReaderWriter()->ConfigsTree();
	candidate.get_child("VideoSource").front().second.put("Name", "Updated source");
	command.put("document", utility::media::MediaConfigJson(candidate));
	BOOST_TEST(post(command).get<bool>("restart_required"));
	BOOST_TEST(get().get<bool>("restart_required"));
	BOOST_TEST(endpoint.Request("POST", "/admin/api/configuration", "{}")->status_code == "403 Forbidden");
}

BOOST_AUTO_TEST_CASE(configuration_passwords_are_write_only_and_boolean_types_survive_save)
{
	Endpoint endpoint;
	// Preserve the enabled flag as a JSON boolean while restoring redacted passwords.
	std::ifstream source("../../server_configs/users.config");
	std::string common((std::istreambuf_iterator<char>(source)), {});
	common.replace(common.find("\"a1\""), 4, "\"admin-secret-must-not-leak\"");
	std::ofstream(endpoint.path + "/users.config") << common;
	auto response = endpoint.Request("GET", "/admin/api/configuration");
	const auto body = response->content.string();
	BOOST_TEST(body.find("admin-secret-must-not-leak") == std::string::npos);
	Tree view, file;
	boost::property_tree::read_json(response->content, view);
	for (const auto& [_, item] : view.get_child("files")) if (item.get<std::string>("name") == "users.config") file = item;
	BOOST_TEST(file.get<std::string>("document").find("__UNCHANGED_SECRET__") != std::string::npos);
	Tree command;
	command.put("file", "users.config");
	command.put("revision", file.get<std::string>("revision"));
	command.put("document", file.get<std::string>("document"));
	std::ostringstream json;
	boost::property_tree::write_json(json, command);
	response = endpoint.Request("POST", "/admin/api/configuration", json.str(),
		{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "configuration"}});
	BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
	Tree result;
	boost::property_tree::read_json(response->content, result);
	BOOST_TEST(result.get<bool>("restart_required"));
	Tree saved;
	boost::property_tree::read_json(endpoint.path + "/users.config", saved);
	BOOST_TEST(saved.get_child("users").front().second.get<std::string>("password") == "admin-secret-must-not-leak");
	// The saved bytes must still satisfy the schema's boolean-only enabled fields.
	std::ifstream input(endpoint.path + "/users.config");
	utility::ValidateConfig("users.config", std::string((std::istreambuf_iterator<char>(input)), {}));
}


BOOST_AUTO_TEST_CASE(account_management_preserves_passwords_and_rejects_administrator_lockout)
{
	Endpoint endpoint;
	auto save = [&](const std::string& document, const std::string& expected = "200 OK") {
		auto response = endpoint.Request("GET", "/admin/api/configuration");
		Tree view, command;
		boost::property_tree::read_json(response->content, view);
		for (const auto& [_, item] : view.get_child("files"))
			if (item.get<std::string>("name") == "users.config")
				command.put("revision", item.get<std::string>("revision"));
		command.put("file", "users.config");
		command.put("document", document);
		std::ostringstream json;
		boost::property_tree::write_json(json, command);
		response = endpoint.Request("POST", "/admin/api/configuration", json.str(),
			{{"Content-Type", "application/json"}, {"X-ONVIF-Admin", "configuration"}});
		BOOST_REQUIRE_EQUAL(response->status_code, expected);
		return response->content.string();
	};
	const std::string admin = R"({"login":"a","password":"__UNCHANGED_SECRET__","type":"administrator","enabled":true})";
	const std::string created = R"({"login":"new-account","password":"new-secret","type":"operator","enabled":true})";
	save("{\"users\":[" + admin + "," + created + "]}");
	Tree stored;
	boost::property_tree::read_json(endpoint.path + "/users.config", stored);
	BOOST_TEST(stored.get_child("users").size() == 2u);
	BOOST_TEST(stored.get_child("users").front().second.get<std::string>("password") == "admin-secret-must-not-leak");
	BOOST_TEST(stored.get_child("users").back().second.get<std::string>("password") == "new-secret");
	const auto rejected = save(R"({"users":[{"login":"a","password":"__UNCHANGED_SECRET__","type":"administrator","enabled":false}]})", "400 Bad Request");
	BOOST_TEST(rejected.find("LastAdministrator") != std::string::npos);
	boost::property_tree::read_json(endpoint.path + "/users.config", stored);
	BOOST_TEST(stored.get_child("users").size() == 2u);
	BOOST_TEST(stored.get_child("users").front().second.get<bool>("enabled"));
	save("{\"users\":[" + admin + R"(,{"login":"new-account","password":"__UNCHANGED_SECRET__","type":"operator","enabled":false}]})");
	boost::property_tree::read_json(endpoint.path + "/users.config", stored);
	BOOST_TEST(!stored.get_child("users").back().second.get<bool>("enabled"));
	BOOST_TEST(stored.get_child("users").back().second.get<std::string>("password") == "new-secret");
	save("{\"users\":[" + admin + "]}");
	boost::property_tree::read_json(endpoint.path + "/users.config", stored);
	BOOST_TEST(stored.get_child("users").size() == 1u);
}

BOOST_AUTO_TEST_CASE(media_json_preserves_default_namespace_objects_and_empty_filter_arrays)
{
	Tree media;
	boost::property_tree::read_json("../../server_configs/media_profiles.config", media);
	Tree filter, namespaces, filters;
	filter.put("Kind", "TopicExpression");
	filter.put("Dialect", "http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet");
	filter.put("Expression", "topic:RuleEngine//.");
	namespaces.push_back({"", Tree("urn:default")});
	namespaces.push_back({"topic", Tree("http://www.onvif.org/ver10/topics")});
	filter.put_child("Namespaces", namespaces);
	filters.push_back({"", filter});
	media.get_child("Metadata").front().second.put_child("Filters", filters);
	BOOST_CHECK_NO_THROW(utility::ValidateConfig("media_profiles.config", utility::media::MediaConfigJson(media)));
	media.get_child("Metadata").front().second.put_child("Filters", Tree{});
	BOOST_CHECK_NO_THROW(utility::ValidateConfig("media_profiles.config", utility::media::MediaConfigJson(media)));
}

BOOST_AUTO_TEST_SUITE_END()
