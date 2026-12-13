#include "../Server.h"
#include "../Simple-Web-Server/client_http.hpp"
#include "../include/LoggerFactories.h"
#include "../onvif/OnvifRequest.h"
#include "../onvif_services/IOnvifService.h"
#include "../onvif_services/recording_control_service.h"
#include "../utility/ChannelTopology.h"
#include "../utility/DeviceIo.h"
#include "../utility/MediaProfilesManager.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <map>
#include <set>
#include <thread>
#include <tuple>

#include <boost/test/unit_test.hpp>

#include <boost/algorithm/hex.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <filesystem>
#include <fstream>
#include <openssl/evp.h>

namespace pt = boost::property_tree;

BOOST_AUTO_TEST_CASE(device_service_configs_test)
{
	// check real config file
	std::fstream config_file("../../server_configs/device.config", std::ios_base::in);
	if (!config_file.is_open())
		BOOST_TEST_FAIL("Could not open device config");

	pt::ptree configs;
	pt::read_json(config_file, configs);

	BOOST_CHECK_MESSAGE(!configs.empty(), "Could not open device config");

	auto getservices_configs = configs.find("GetServices");
	BOOST_CHECK_MESSAGE(getservices_configs != configs.not_found(), "Not found GetService configs");

	// BOOST_TEST();
}

namespace
{
struct DeviceTestServer : osrv::IOnvifServer
{
	DeviceTestServer(const std::string& path, std::function<void()> reboot)
			: IOnvifServer(path, std::shared_ptr<ILogger>(ConsoleLoggerFactory().GetLogger(ILogger::LVL_ERR)))
	{
		server_configs_ = osrv::read_server_configs(path + "/common.config");
		server_configs_->reboot = std::move(reboot);
	}
};
struct DeviceEndpoint
{
	const std::string path = "../../server_configs";
	std::shared_ptr<DeviceTestServer> server;
	std::thread worker;
	std::unique_ptr<SimpleWeb::Client<SimpleWeb::HTTP>> client;
	DeviceEndpoint(std::function<void()> reboot = {}, osrv::AUTH_SCHEME scheme = osrv::AUTH_SCHEME::NONE,
								 bool mediaServices = false, bool replayService = false,
								 std::function<void(DeviceTestServer&)> configureRecording = {},
								 std::shared_ptr<osrv::device_io::Controller> io = {})
			: server(std::make_shared<DeviceTestServer>(path, reboot))
	{
		server->GetServerConfigs()->device_io = std::move(io);
		server->GetServerConfigs()->auth_scheme_ = scheme;
		server->GetServerConfigs()->digest_session_ = std::make_shared<utility::digest::DigestSessionImpl>();
		server->GetServerConfigs()->digest_session_->set_users_list(server->GetServerConfigs()->system_users_);
		server->DeviceService()->Run();
		if (configureRecording)
		{
			configureRecording(*server);
			server->RecordingControlService()->Run();
			if (server->GetServerConfigs()->receiver_enabled)
				server->ReceiverService()->Run();
		}
		if (replayService)
			server->ReplayControlService()->Run();
		if (mediaServices)
		{
			server->MediaService()->Run();
			server->Media2Service()->Run();
			server->DeviceIOService()->Run();
		}
		auto http = server->GetHttpServer();
		http->config.address = "127.0.0.1";
		http->config.port = 0;
		std::promise<unsigned short> port;
		auto ready = port.get_future();
		worker = std::thread([http, &port] { http->start([&port](unsigned short value) { port.set_value(value); }); });
		client = std::make_unique<SimpleWeb::Client<SimpleWeb::HTTP>>("127.0.0.1:" + std::to_string(ready.get()));
		client->config.timeout = 5;
	}
	~DeviceEndpoint()
	{
		server->GetHttpServer()->stop();
		worker.join();
	}
	auto Call(const std::string& operation = "<d:SystemReboot/>",
						const std::string& ns = "http://www.onvif.org/ver10/device/wsdl")
	{
		return client->request("POST", "/onvif/device_service",
													 "<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' xmlns:d='" + ns +
															 "'><s:Body>" + operation + "</s:Body></s:Envelope>",
													 {{"Connection", "close"}});
	}
	auto Replay(const std::string& action, const std::string& operation, const std::string& header = {})
	{
		return client->request("POST", "/onvif/replay_service",
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
				"xmlns:r='http://www.onvif.org/ver10/replay/wsdl' xmlns:tt='http://www.onvif.org/ver10/schema'>"
				+ header + "<s:Body>" + operation + "</s:Body></s:Envelope>",
				{{"Connection", "close"}, {"Content-Type", "application/soap+xml; action=\"" +
						osrv::SERVICE_URI::REPLAY + "/" + action + "\""}});
	}
	auto Recording(const std::string& action, const std::string& operation, const std::string& header = {})
	{
		return ArchiveCall("recording", osrv::SERVICE_URI::RECORDING, action, operation, header);
	}
	auto Receiver(const std::string& action, const std::string& operation, const std::string& header = {})
	{
		return ArchiveCall("receiver", osrv::SERVICE_URI::RECEIVER, action, operation, header);
	}
	std::shared_ptr<SimpleWeb::Client<SimpleWeb::HTTP>::Response> ArchiveCall(const std::string& service,
		const std::string& ns, const std::string& action, const std::string& operation, const std::string& header)
	{
		return client->request("POST", "/onvif/" + service + "_service",
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' xmlns:r='" + ns + "' xmlns:tt='http://www.onvif.org/ver10/schema'>"
				+ header + "<s:Body>" + operation + "</s:Body></s:Envelope>",
				{{"Connection", "close"}, {"Content-Type", "application/soap+xml; action=\"" + ns + "/" + action + "\""}});
	}

};

const std::string getReplay = "GetReplayConfiguration";
const std::string setReplay = "SetReplayConfiguration";

std::string ReplayConfiguration(const std::string& duration)
{
	return "<r:SetReplayConfiguration><r:Configuration><tt:SessionTimeout>" + duration +
			"</tt:SessionTimeout></r:Configuration></r:SetReplayConfiguration>";
}

pt::ptree ParseReplayBody(const auto& response, const std::string& status)
{
	BOOST_REQUIRE(response->status_code.starts_with(status + " "));
	pt::ptree xml;
	pt::read_xml(response->content, xml);
	const auto& envelope = xml.get_child("s:Envelope");
	BOOST_CHECK_EQUAL(envelope.template get<std::string>("<xmlattr>.xmlns:s"),
			"http://www.w3.org/2003/05/soap-envelope");
	BOOST_CHECK_EQUAL(envelope.template get<std::string>("<xmlattr>.xmlns:trp"), osrv::SERVICE_URI::REPLAY);
	BOOST_CHECK_EQUAL(envelope.template get<std::string>("<xmlattr>.xmlns:tt"), "http://www.onvif.org/ver10/schema");
	return envelope.get_child("s:Body");
}

std::string UsernameToken(const std::string& login, const std::string& password, char nonce)
{
	const auto created =
			boost::posix_time::to_iso_extended_string(boost::posix_time::microsec_clock::universal_time()) + "Z";
	return "<s:Header><Security xmlns='http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd'>"
			"<UsernameToken><Username>" + login + "</Username><Password>" + password +
			"</Password><Nonce>AAAAAAAAAAA" + nonce + "</Nonce><Created "
			"xmlns='http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd'>" +
			created + "</Created></UsernameToken></Security></s:Header>";
}

struct RecordingFixture
{
	const std::filesystem::path archivePath = std::filesystem::temp_directory_path() /
			("onvif-recording-endpoint-" + boost::uuids::to_string(boost::uuids::random_generator()()));

	const std::string topologyPath = archivePath.string() + ".config";

	~RecordingFixture()
	{
		std::error_code ignored;
		std::filesystem::remove(archivePath, ignored);
		std::filesystem::remove(topologyPath, ignored);
	}

	void Configure(DeviceTestServer& server, bool audio = true)
	{
		auto& manager = *server.MediaProfilesManager();
		auto path = server.ConfigsPath() + "/channels.config";
		if (!audio)
		{
			pt::ptree topology;
			pt::read_json(path, topology);
			for (auto& [_, channel] : topology.get_child("channels"))
			{
				channel.put("audioOutput.mode", "disabled");
				auto& media = channel.get_child("media");
				for (const auto* key : {"AudioSources", "AudioSource", "AudioEncoder"})
					media.put_child(key, {});
				media.erase("AudioOutput");
				media.erase("AudioDecoder");
				for (auto& [unused, profile] : media.get_child("MediaProfiles"))
					for (const auto* key : {"AudioSource", "AudioEncoder", "AudioOutput", "AudioDecoder"})
						profile.erase(key);
			}
			std::ofstream output(topologyPath);
			output << utility::media::ChannelConfigJson(topology);
			BOOST_REQUIRE(output.good());
			path = topologyPath;
		}
		manager.ActivateTopology(path);
		auto config = server.GetServerConfigs();
		config->archive = std::make_shared<osrv::RecordingArchive>(archivePath.string());
		config->archive->SetProfiles(server.RecordingSources());
		config->archive->Resume({});
		config->recording_capabilities = std::make_shared<const pt::ptree>(
				osrv::RecordingControlCapabilities(*manager.Topology(), config->archive->Snapshot()));
	}

};

pt::ptree RecordingBody(const auto& response, const std::string& status)
{
	BOOST_REQUIRE(response->status_code.starts_with(status + " "));
	pt::ptree xml;
	pt::read_xml(response->content, xml);
	return xml.get_child("s:Envelope.s:Body");
}

} // namespace

BOOST_AUTO_TEST_CASE(recording_options_at_configured_route)
{
	RecordingFixture fixture;
	osrv::RecordingArchive::Entry entry;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false, [&](auto& server) {
		fixture.Configure(server);
		const auto source = server.RecordingSource("Channel0", "ProfileToken0");
		BOOST_REQUIRE(source);
		entry = server.GetServerConfigs()->archive->Start(*source);
	});
	const std::string action = "GetRecordingOptions";
	const auto operation = [](const std::string& arguments) {
		return "<r:GetRecordingOptions>" + arguments + "</r:GetRecordingOptions>";
	};
	const auto token = [](const std::string& value) {
		return "<r:RecordingToken>" + value + "</r:RecordingToken>";
	};
	char nonce = 'A';
	const auto call = [&](const std::string& request) {
		return endpoint.Recording(action, request, UsernameToken("u", "u1", nonce++));
	};
	const auto valid = operation(token(entry.token));
	const auto denied = RecordingBody(endpoint.Recording(action, valid), "400");
	BOOST_CHECK_EQUAL(denied.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:NotAuthorized");

	const auto checkOptions = [&](const std::string& request, const std::string& profile) {
		const auto body = RecordingBody(call(request), "200");
		const auto& options = body.get_child("trc:GetRecordingOptionsResponse.trc:Options");
		BOOST_REQUIRE_EQUAL(options.size(), 2);
		BOOST_CHECK_EQUAL(options.front().first, "trc:Job");
		BOOST_CHECK_EQUAL(options.back().first, "trc:Track");
		BOOST_CHECK_EQUAL(options.get<int>("trc:Job.<xmlattr>.Spare"), 1);
		const auto compatible = options.get<std::string>("trc:Job.<xmlattr>.CompatibleSources");
		if (!profile.empty())
			BOOST_CHECK(compatible.find(profile) != std::string::npos);
		else
			BOOST_CHECK(compatible.find(entry.source.profile) == std::string::npos);
		for (const auto* attribute : {"SpareTotal", "SpareVideo", "SpareAudio", "SpareMetadata"})
			BOOST_CHECK_EQUAL(options.get<int>(std::string("trc:Track.<xmlattr>.") + attribute), 0);
	};
	checkOptions(valid, entry.source.profile);
	endpoint.server->GetServerConfigs()->archive->Clear(entry.source.channel);
	checkOptions("<!-- recording options --><GetRecordingOptions xmlns='" + osrv::SERVICE_URI::RECORDING + "'><RecordingToken>" + entry.token +
			"</RecordingToken></GetRecordingOptions>", entry.source.profile);
	{
		auto& manager = *endpoint.server->MediaProfilesManager();
		const auto lock = manager.Lock();
		manager.GetProfileByToken(entry.source.profile).erase("VideoEncoder");
	}
	checkOptions(valid, "");

	const auto faultCode = [&](const std::string& request) {
		return RecordingBody(call(request), "400").get_child("s:Fault.s:Code");
	};
	for (const auto& unknown : {entry.jobToken, std::string("unknown"), std::string{}, " " + entry.token})
	{
		const auto code = faultCode(operation(token(unknown)));
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Value"), "s:Sender");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Value"), "ter:InvalidArgVal");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Subcode.s:Value"), "ter:NoRecording");
	}
	for (const auto& args : {std::string{}, token(entry.token) + token(entry.token),
			std::string("<r:RecordingToken><r:Other/></r:RecordingToken>"),
			std::string("<r:RecordingToken invalid='1'/>"), token(std::string(65, 'x'))})
	{
		const auto code = faultCode(operation(args));
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Value"), "s:Sender");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Value"), "ter:InvalidArgs");
	}
	const auto unqualified = faultCode(operation("<RecordingToken>" + entry.token + "</RecordingToken>"));
	BOOST_CHECK_EQUAL(unqualified.get<std::string>("s:Subcode.s:Value"), "ter:TagMismatch");

	std::string unicode;
	for (int i = 0; i < 64; ++i)
		unicode += "&#xE9;";
	BOOST_CHECK_EQUAL(faultCode(operation(token(unicode))).get<std::string>("s:Subcode.s:Subcode.s:Value"),
			"ter:NoRecording");
	BOOST_CHECK_EQUAL(faultCode(operation(token(unicode + "x"))).get<std::string>("s:Subcode.s:Value"),
			"ter:InvalidArgs");
}

BOOST_AUTO_TEST_CASE(recording_service_capabilities_are_fixed_at_startup)
{
	RecordingFixture fixture;
	const auto capabilities = [](DeviceEndpoint& endpoint) {
		const auto body = RecordingBody(endpoint.Recording("GetServiceCapabilities", "<r:GetServiceCapabilities/>"), "200");
		return body.get_child("trc:GetServiceCapabilitiesResponse.trc:Capabilities.<xmlattr>");
	};
	const auto check = [](const pt::ptree& caps, int capacity, const std::string& encodings) {
		BOOST_CHECK_EQUAL(caps.get<std::string>("Options"), "true");
		BOOST_CHECK_EQUAL(caps.get<std::string>("DynamicRecordings"), "true");
		BOOST_CHECK_EQUAL(caps.get<std::string>("DynamicTracks"), "true");
		BOOST_CHECK_EQUAL(caps.get<std::string>("MetadataRecording"), "true");
		BOOST_CHECK_EQUAL(caps.get<std::string>("Encoding"), encodings);
		const auto rate = caps.get<float>("MaxRate");
		const auto total = caps.get<float>("MaxTotalRate");
		BOOST_CHECK(std::isfinite(rate));
		BOOST_CHECK(std::isfinite(total));
		BOOST_CHECK_GT(rate, 0);
		BOOST_CHECK_GE(total, rate);
		BOOST_CHECK_EQUAL(caps.get<int>("MaxRecordings"), capacity);
		BOOST_CHECK_EQUAL(caps.get<int>("MaxRecordingJobs"), capacity * 2);
	};
	float audioRate = 0;
	{
		DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false,
				[&](auto& server) { fixture.Configure(server); });
		const auto initial = capabilities(endpoint);
		const auto slots = endpoint.server->MediaProfilesManager()->Topology()->Channels().size();
		BOOST_REQUIRE_EQUAL(slots, 1);
		check(initial, 17, "JPEG G711 G726");
		audioRate = initial.get<float>("MaxRate");
		const auto invalid = RecordingBody(endpoint.Recording("GetServiceCapabilities",
				"<r:GetServiceCapabilities><r:Unexpected/></r:GetServiceCapabilities>"), "400");
		BOOST_CHECK_EQUAL(invalid.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgs");

		auto& archive = *endpoint.server->GetServerConfigs()->archive;
		BOOST_CHECK(archive.Snapshot().empty());
		const auto source = endpoint.server->RecordingSource("Channel0", "ProfileToken0");
		BOOST_REQUIRE(source && source->audio);
		archive.Start(*source);
		BOOST_CHECK(capabilities(endpoint) == initial);
		auto retained = *source;
		retained.channel = "RemovedChannel";
		archive.Start(retained);
		archive.Stop(retained.channel);
		BOOST_CHECK(capabilities(endpoint) == initial);
	}
	{
		DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false,
				[&](auto& server) { fixture.Configure(server); });
		// The configured channel also has an archive entry, so it only contributes one slot.
		const auto caps = capabilities(endpoint);
		check(caps, 18, "JPEG G711 G726");
		BOOST_CHECK_EQUAL(caps.get<float>("MaxRate"), audioRate);
		BOOST_CHECK_EQUAL(caps.get<float>("MaxTotalRate"), 18 * audioRate);
	}
	{
		DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false,
				[&](auto& server) { fixture.Configure(server, false); });
		// Saved playable audio remains represented after removing the live audio inputs.
		check(capabilities(endpoint), 18, "JPEG G711");
	}
	{
		RecordingFixture videoOnly;
		DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false,
				[&](auto& server) { videoOnly.Configure(server, false); });
		const auto caps = capabilities(endpoint);
		check(caps, 17, "JPEG");
		BOOST_CHECK_EQUAL(audioRate - caps.get<float>("MaxRate"), 64);
	}
}

BOOST_AUTO_TEST_CASE(recording_and_track_lifecycles_use_soap_actions_and_access_classes)
{
	RecordingFixture fixture;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false, [&](auto& server) { fixture.Configure(server); });
	const auto config = [](const std::string& name, const std::string& duration) {
		return "<r:RecordingConfiguration><tt:Source><tt:SourceId>urn:office:1</tt:SourceId><tt:Name>" + name +
			"</tt:Name><tt:Location/><tt:Description/><tt:Address>rtsp://example.com/office</tt:Address></tt:Source>"
			"<tt:Content>Office</tt:Content><tt:MaximumRetentionTime>" + duration +
			"</tt:MaximumRetentionTime></r:RecordingConfiguration>";
	};
	const auto operation = [](const std::string& name, const std::string& body) {
		return "<r:" + name + ">" + body + "</r:" + name + ">";
	};
	char nonce = 'A';
	const auto call = [&](const std::string& name, const std::string& arguments = "", const std::string& status = "200") {
		const auto response = endpoint.Recording(name, operation(name, arguments), UsernameToken("o", "o1", nonce++));
		BOOST_CHECK(response->header.find("Content-Type")->second.starts_with("application/soap+xml"));
		return RecordingBody(response, status);
	};
	const auto create = operation("CreateRecording", config("Office 1", "PT10S"));
	const auto denied = RecordingBody(endpoint.Recording("CreateRecording", create, UsernameToken("u", "u1", 'z')), "400");
	BOOST_CHECK_EQUAL(denied.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:NotAuthorized");
	const auto mismatch = RecordingBody(endpoint.Recording("DeleteRecording", create, UsernameToken("o", "o1", 'y')), "400");
	BOOST_CHECK_EQUAL(mismatch.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:ActionNotSupported");
	const auto missing = call("CreateRecording", "", "400");
	BOOST_CHECK_EQUAL(missing.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgs");
	const auto created = call("CreateRecording", config("Office 1", "PT10S"));
	const auto token = created.get<std::string>("trc:CreateRecordingResponse.trc:RecordingToken");
	const auto recording = "<r:RecordingToken>" + token + "</r:RecordingToken>";
	auto list = call("GetRecordings");
	const auto& item = list.get_child("trc:GetRecordingsResponse.trc:RecordingItem");
	BOOST_CHECK_EQUAL(item.get<std::string>("tt:RecordingToken"), token);
	BOOST_CHECK_EQUAL(item.get<std::string>("tt:Configuration.tt:MaximumRetentionTime"), "PT0S");
	BOOST_CHECK_EQUAL(item.get_child("tt:Tracks").size(), 3);
	BOOST_CHECK(call("SetRecordingConfiguration", recording + config("Office 2", "PT15S"))
		.get_child("trc:SetRecordingConfigurationResponse").empty());
	const auto updated = call("GetRecordingConfiguration", recording);
	BOOST_CHECK_EQUAL(updated.get<std::string>("trc:GetRecordingConfigurationResponse.trc:RecordingConfiguration.tt:Source.tt:Name"),
		"Office 2");
	const std::string track = "<r:TrackToken>VIDEO001</r:TrackToken>";
	const std::string trackConfig = "<r:TrackConfiguration><tt:TrackType>Audio</tt:TrackType>"
		"<tt:Description>Changed</tt:Description></r:TrackConfiguration>";
	BOOST_CHECK(call("SetTrackConfiguration", recording + track + trackConfig)
		.get_child("trc:SetTrackConfigurationResponse").empty());
	auto read = call("GetTrackConfiguration", recording + track);
	BOOST_CHECK_EQUAL(read.get<std::string>("trc:GetTrackConfigurationResponse.trc:TrackConfiguration.tt:TrackType"), "Video");
	BOOST_CHECK_EQUAL(read.get<std::string>("trc:GetTrackConfigurationResponse.trc:TrackConfiguration.tt:Description"), "Changed");
	const auto full = call("CreateTrack", recording + trackConfig, "500");
	BOOST_CHECK_EQUAL(full.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:MaxTracks");
	BOOST_CHECK(call("DeleteTrack", recording + track).get_child("trc:DeleteTrackResponse").empty());
	const auto options = call("GetRecordingOptions", recording);
	BOOST_CHECK_EQUAL(options.get<int>("trc:GetRecordingOptionsResponse.trc:Options.trc:Track.<xmlattr>.SpareVideo"), 1);
	const auto replacement = call("CreateTrack", recording + "<r:TrackConfiguration><tt:TrackType>Video</tt:TrackType>"
		"<tt:Description/></r:TrackConfiguration>");
	BOOST_CHECK_NE(replacement.get<std::string>("trc:CreateTrackResponse.trc:TrackToken"), "VIDEO001");
	const auto noTrack = call("GetTrackConfiguration", recording + track, "400");
	BOOST_CHECK_EQUAL(noTrack.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:NoTrack");
	BOOST_CHECK(call("DeleteRecording", recording).get_child("trc:DeleteRecordingResponse").empty());
	const auto noRecording = call("GetRecordingConfiguration", recording, "400");
	BOOST_CHECK_EQUAL(noRecording.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:NoRecording");
	auto& archive = *endpoint.server->GetServerConfigs()->archive;
	for (std::size_t index = 0; index < archive.StandaloneCapacity(); ++index)
		archive.CreateRecording({});
	const auto fullArchive = call("CreateRecording", config("Full", "PT0S"), "500");
	BOOST_CHECK_EQUAL(fullArchive.get<std::string>("s:Fault.s:Code.s:Value"), "s:Receiver");
	BOOST_CHECK_EQUAL(fullArchive.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:MaxRecordings");
}

BOOST_AUTO_TEST_CASE(receiver_soap_discovery_persistence_and_access)
{
	RecordingFixture fixture;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, false, [&](auto& server) {
		fixture.Configure(server);
		server.GetServerConfigs()->receiver_enabled = true;
	});
	const auto caps = RecordingBody(endpoint.Receiver("GetServiceCapabilities", "<r:GetServiceCapabilities/>"), "200");
	BOOST_CHECK_EQUAL(caps.get<unsigned>("trv:GetServiceCapabilitiesResponse.trv:Capabilities.<xmlattr>.SupportedReceivers"),
		osrv::RecordingArchive::ReceiverCapacity);
	const std::string configuration = "<r:Configuration><tt:Mode>NeverConnect</tt:Mode>"
		"<tt:MediaUri>rtsp://127.0.0.1:8554/source</tt:MediaUri><tt:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream>"
		"<tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></tt:StreamSetup></r:Configuration>";
	const auto create = "<r:CreateReceiver>" + configuration + "</r:CreateReceiver>";
	const auto denied = RecordingBody(endpoint.Receiver("CreateReceiver", create, UsernameToken("u", "u1", 'z')), "400");
	BOOST_CHECK_EQUAL(denied.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:NotAuthorized");
	char nonce = 'A';
	const auto call = [&](const std::string& action, const std::string& args, const std::string& status = "200") {
		return RecordingBody(endpoint.Receiver(action, "<r:" + action + ">" + args + "</r:" + action + ">",
			UsernameToken("o", "o1", nonce++)), status);
	};
	auto invalid = configuration;
	invalid.replace(invalid.find("RTP-Unicast"), 11, "RTP-Multicast");
	BOOST_CHECK_EQUAL(call("CreateReceiver", invalid, "400").get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"),
		"ter:BadConfiguration");
	const auto created = call("CreateReceiver", configuration);
	const auto token = created.get<std::string>("trv:CreateReceiverResponse.trv:Receiver.tt:Token");
	const auto argument = "<r:ReceiverToken>" + token + "</r:ReceiverToken>";
	BOOST_CHECK_EQUAL(call("GetReceiverState", argument).get<std::string>(
		"trv:GetReceiverStateResponse.trv:ReceiverState.tt:State"), "NotConnected");
	BOOST_CHECK(call("SetReceiverMode", argument + "<r:Mode>AutoConnect</r:Mode>")
		.get_child("trv:SetReceiverModeResponse").empty());
	osrv::RecordingArchive persisted(fixture.archivePath.string());
	BOOST_CHECK_EQUAL(persisted.GetReceiver(token).configuration.mode, "AutoConnect");
	BOOST_CHECK(call("DeleteReceiver", argument).get_child("trv:DeleteReceiverResponse").empty());
	BOOST_CHECK_EQUAL(call("GetReceiver", argument, "400").get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"),
		"ter:UnknownToken");
}

BOOST_AUTO_TEST_CASE(receiver_soap_preserves_scoped_ipv6_configuration)
{
	RecordingFixture fixture;
	std::string token;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, false, false, [&](auto& server) {
		fixture.Configure(server);
		auto& configs = *server.GetServerConfigs();
		configs.receiver_enabled = true;
		token = configs.archive->CreateReceiver({"NeverConnect", "rtsp://127.0.0.1:8554/source", "RTSP"}).token;
	});
	const auto call = [&](const std::string& action, const std::string& args, const std::string& status = "200") {
		return RecordingBody(endpoint.Receiver(action, "<r:" + action + ">" + args + "</r:" + action + ">"), status);
	};
	const auto argument = "<r:ReceiverToken>" + token + "</r:ReceiverToken>";
	const std::string unbracketedUri = "rtsp://fe80::123a:c497:c7a3:53a6%10:8555/G711_Stream1";
	const std::string normalizedUri = "rtsp://[fe80::123a:c497:c7a3:53a6%2510]:8555/G711_Stream1";
	const auto scopedConfig = [](const std::string& uri) {
		return "<r:Configuration><Mode xmlns='http://www.onvif.org/ver10/schema'>AlwaysConnect</Mode>"
			"<MediaUri xmlns='http://www.onvif.org/ver10/schema'>" + uri +
			"</MediaUri><StreamSetup xmlns='http://www.onvif.org/ver10/schema'><Stream>RTP-Unicast</Stream>"
			"<Transport><Protocol>RTSP</Protocol></Transport></StreamSetup></r:Configuration>";
	};
	const auto read = [&] {
		return call("GetReceiver", argument).get_child("trv:GetReceiverResponse.trv:Receiver.tt:Configuration");
	};
	BOOST_CHECK(call("ConfigureReceiver", argument + scopedConfig(unbracketedUri))
		.get_child("trv:ConfigureReceiverResponse").empty());
	const auto scoped = read();
	BOOST_CHECK_EQUAL(scoped.get<std::string>("tt:MediaUri"), normalizedUri);
	BOOST_CHECK_EQUAL(scoped.get<std::string>("tt:Mode"), "AlwaysConnect");
	BOOST_CHECK_EQUAL(scoped.get<std::string>("tt:StreamSetup.tt:Stream"), "RTP-Unicast");
	BOOST_CHECK_EQUAL(scoped.get<std::string>("tt:StreamSetup.tt:Transport.tt:Protocol"), "RTSP");
	const auto receivers = call("GetReceivers", "");
	BOOST_CHECK_EQUAL(receivers.get<std::string>(
		"trv:GetReceiversResponse.trv:Receivers.tt:Configuration.tt:MediaUri"), normalizedUri);
	for (const auto* invalidUri : {"rtsp://fe80::gg%10:8555/stream", "rtsp://[fe80:::1]:8555/stream",
		"rtsp://fe80::1%eth0:8555/stream", "rtsp://fe80::1%:8555/stream", "rtsp://fe80::1%0:8555/stream",
		"rtsp://fe80::1%4294967296:8555/stream", "rtsp://fe80::1%10:abc/stream",
		"rtsp://fe80::1%10:0/stream", "rtsp://fe80::1%10:65536/stream", "rtsp://fe80::1%10:/stream"})
	{
		BOOST_TEST_CONTEXT(invalidUri)
		{
			const auto fault = call("ConfigureReceiver", argument + scopedConfig(invalidUri), "400");
			BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Value"), "s:Sender");
			BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgVal");
			BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:BadConfiguration");
			BOOST_CHECK(read() == scoped);
		}
	}
	osrv::RecordingArchive reloaded(fixture.archivePath.string());
	BOOST_CHECK_EQUAL(reloaded.GetReceiver(token).configuration.uri, unbracketedUri);
	BOOST_CHECK(call("ConfigureReceiver", argument + scopedConfig(normalizedUri))
		.get_child("trv:ConfigureReceiverResponse").empty());
	BOOST_CHECK(read() == scoped);

	const auto created = call("CreateReceiver", scopedConfig(unbracketedUri));
	BOOST_CHECK_EQUAL(created.get<std::string>(
		"trv:CreateReceiverResponse.trv:Receiver.tt:Configuration.tt:MediaUri"), normalizedUri);
}

BOOST_AUTO_TEST_CASE(recording_job_soap_returns_configuration_and_preempts_seeded_track)
{
	RecordingFixture fixture;
	osrv::RecordingArchive::Entry seed;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, false, false, [&](auto& server) {
		fixture.Configure(server);
		seed = server.GetServerConfigs()->archive->Start(*server.RecordingSource("Channel0", "ProfileToken0"));
	});
	const auto call = [&](const std::string& name, const std::string& arguments, const std::string& status = "200") {
		return RecordingBody(endpoint.Recording(name, "<r:" + name + ">" + arguments + "</r:" + name + ">"), status);
	};
	const auto config = [&](const std::string& destination) {
		return "<r:JobConfiguration><tt:RecordingToken>" + seed.token +
			"</tt:RecordingToken><tt:Mode>Active</tt:Mode><tt:Priority>2</tt:Priority><tt:Source>"
			"<tt:SourceToken Type='http://www.onvif.org/ver10/schema/Profile'><tt:Token>ProfileToken0</tt:Token></tt:SourceToken>"
			"<tt:Tracks><tt:SourceTag>Video</tt:SourceTag><tt:Destination>" + destination +
			"</tt:Destination></tt:Tracks></tt:Source></r:JobConfiguration>";
	};
	const auto argument = [](const std::string& token) { return "<r:JobToken>" + token + "</r:JobToken>"; };
	const auto state = [&](const std::string& token) {
		return call("GetRecordingJobState", argument(token))
			.get<std::string>("trc:GetRecordingJobStateResponse.trc:State.tt:State");
	};
	auto invalid = call("CreateRecordingJob", config("VIDEO001"), "400");
	BOOST_CHECK_EQUAL(invalid.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:BadConfiguration");
	const auto created = call("CreateRecordingJob", config("Video"));
	const auto token = created.get<std::string>("trc:CreateRecordingJobResponse.trc:JobToken");
	BOOST_CHECK_EQUAL(created.get<int>("trc:CreateRecordingJobResponse.trc:JobConfiguration.tt:Priority"), 2);
	BOOST_CHECK_EQUAL(state(token), "Active");
	BOOST_CHECK_EQUAL(state(seed.jobToken), "PartiallyActive");
	BOOST_CHECK(call("DeleteRecordingJob", argument(token)).get_child("trc:DeleteRecordingJobResponse").empty());
	BOOST_CHECK_EQUAL(state(seed.jobToken), "Active");
	BOOST_CHECK(call("DeleteRecordingJob", argument(seed.jobToken)).get_child("trc:DeleteRecordingJobResponse").empty());
	const auto deleted = call("GetRecordingJobState", argument(seed.jobToken), "400");
	BOOST_CHECK_EQUAL(deleted.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:NoRecordingJob");
}

BOOST_AUTO_TEST_CASE(recording_job_soap_configures_automatic_receivers_on_create_and_set)
{
	RecordingFixture fixture;
	std::string recording;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, false, false, [&](auto& server) {
		fixture.Configure(server);
		auto& configs = *server.GetServerConfigs();
		configs.receiver_enabled = true;
		configs.ipv4_address_ = "0.0.0.0";
		configs.rtsp_port_ = "8557";
		configs.advertised_rtsp_port_ = 18557;
		recording = configs.archive->CreateRecording({});
	});
	const auto jobCall = [&](const std::string& action, const std::string& args) {
		return RecordingBody(endpoint.Recording(action, "<r:" + action + ">" + args + "</r:" + action + ">"), "200")
			.get_child("trc:" + action + "Response");
	};
	const auto receiverCall = [&](const std::string& action, const std::string& token,
								  const std::string& config = "", const std::string& status = "200") {
		return RecordingBody(endpoint.Receiver(action, "<r:" + action + "><r:ReceiverToken>" + token +
			"</r:ReceiverToken>" + config + "</r:" + action + ">"), status);
	};
	const auto sourceToken = [](const boost::property_tree::ptree& response) {
		const auto& source = response.get_child("trc:JobConfiguration.tt:Source");
		BOOST_CHECK(!source.get_child_optional("tt:AutoCreateReceiver"));
		BOOST_CHECK_EQUAL(source.get<std::string>("tt:SourceToken.<xmlattr>.Type"),
			"http://www.onvif.org/ver10/schema/Receiver");
		return source.get<std::string>("tt:SourceToken.tt:Token");
	};
	const std::string configuration = "<r:JobConfiguration><tt:RecordingToken>" + recording +
		"</tt:RecordingToken><tt:Mode>Idle</tt:Mode><tt:Priority>1</tt:Priority>"
		"<tt:Source><tt:AutoCreateReceiver>true</tt:AutoCreateReceiver></tt:Source></r:JobConfiguration>";
	const auto created = jobCall("CreateRecordingJob", configuration);
	const auto argument = "<r:JobToken>" + created.get<std::string>("trc:JobToken") + "</r:JobToken>";
	const auto initial = sourceToken(created);
	const auto read = [&](const std::string& token) {
		return receiverCall("GetReceiver", token).get_child("trv:GetReceiverResponse.trv:Receiver.tt:Configuration");
	};
	const auto checkDefault = [&](const std::string& token, const std::string& address) {
		const auto config = read(token);
		BOOST_CHECK_EQUAL(config.get<std::string>("tt:Mode"), "AutoConnect");
		BOOST_CHECK_EQUAL(config.get<std::string>("tt:MediaUri"), address + ":8557/Live&HighStream");
		BOOST_CHECK_EQUAL(config.get<std::string>("tt:StreamSetup.tt:Stream"), "RTP-Unicast");
		BOOST_CHECK_EQUAL(config.get<std::string>("tt:StreamSetup.tt:Transport.tt:Protocol"), "RTSP");
	};
	checkDefault(initial, "rtsp://127.0.0.1");
	endpoint.server->GetServerConfigs()->ipv4_address_ = "127.0.0.2";
	const auto replacement = sourceToken(jobCall("SetRecordingJobConfiguration", argument + configuration));
	BOOST_CHECK_NE(initial, replacement);
	checkDefault(replacement, "rtsp://127.0.0.2");
	BOOST_CHECK_EQUAL(sourceToken(jobCall("GetRecordingJobConfiguration", argument)), replacement);
	BOOST_CHECK_EQUAL(receiverCall("GetReceiver", initial, "", "400").get<std::string>(
		"s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:UnknownToken");
	receiverCall("ConfigureReceiver", replacement, "<r:Configuration><tt:Mode>NeverConnect</tt:Mode>"
		"<tt:MediaUri>rtsp://127.0.0.1:8555/explicit</tt:MediaUri><tt:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream>"
		"<tt:Transport><tt:Protocol>UDP</tt:Protocol></tt:Transport></tt:StreamSetup></r:Configuration>");
	BOOST_CHECK_EQUAL(read(replacement).get<std::string>("tt:MediaUri"), "rtsp://127.0.0.1:8555/explicit");
	jobCall("DeleteRecordingJob", argument);
	BOOST_CHECK_EQUAL(receiverCall("GetReceiver", replacement, "", "400").get<std::string>(
		"s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:UnknownToken");
}

BOOST_AUTO_TEST_CASE(replay_session_timeout_duration)
{
	using namespace osrv::replay;
	for (const auto& [duration, seconds] : {
			 std::pair{"PT1M30S", 90u}, std::pair{"\tPT90.000S\r\n", 90u}, std::pair{"P0Y0M0DT90S", 90u},
			 std::pair{"PT10S", 10u}, std::pair{"PT3600S", 3600u}, std::pair{"PT1H", 3600u}})
	{
		BOOST_TEST_CONTEXT(duration)
		{
			const auto result = ParseSessionTimeout(duration);
			BOOST_CHECK(result.status == DurationStatus::Valid);
			BOOST_CHECK_EQUAL(result.seconds, seconds);
		}
	}
	for (const auto* duration : {"PT9S", "PT3601S", "-PT90S", "PT90.0001S", "P1MT90S", "P1D",
															 "PT184467440737095516160S", "P999999999999999999999999D"})
		BOOST_CHECK_MESSAGE(ParseSessionTimeout(duration).status == DurationStatus::Unsupported, duration);
	for (const auto* duration : {"", "P", "PT", "P0DT", "+PT90S", "PT90.S", "P1.5D", "PT1S1M",
															 "PT1M 30S", "PT90S0S", "PT184467440737095516160Q"})
		BOOST_CHECK_MESSAGE(ParseSessionTimeout(duration).status == DurationStatus::Malformed, duration);
	BOOST_CHECK_EQUAL(osrv::ServerConfigs{}.replay_session_timeout.load(), DefaultSessionTimeout);
}

BOOST_AUTO_TEST_CASE(replay_configuration_at_configured_route)
{
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, false, true);
	const auto read = [&](const std::string& request) {
		const auto body = ParseReplayBody(endpoint.Replay(getReplay, request), "200");
		BOOST_REQUIRE_EQUAL(body.size(), 1u);
		const auto& response = body.get_child("trp:GetReplayConfigurationResponse");
		BOOST_REQUIRE_EQUAL(response.size(), 1u);
		const auto& config = response.get_child("trp:Configuration");
		BOOST_REQUIRE_EQUAL(config.size(), 1u);
		return config.get<std::string>("tt:SessionTimeout");
	};
	BOOST_CHECK_EQUAL(read("<GetReplayConfiguration xmlns='http://www.onvif.org/ver10/replay/wsdl'/>"), "PT60S");
	for (const auto& [input, output] : {std::pair{"PT10S", "PT10S"}, std::pair{"PT3600S", "PT3600S"},
			std::pair{"PT1M30S", "PT90S"}})
	{
		const auto body = ParseReplayBody(endpoint.Replay(setReplay, ReplayConfiguration(input)), "200");
		BOOST_REQUIRE_EQUAL(body.size(), 1u);
		const auto& result = body.get_child("trp:SetReplayConfigurationResponse");
		BOOST_CHECK(result.empty());
		BOOST_CHECK(result.data().empty());
		BOOST_CHECK_EQUAL(read("<r:GetReplayConfiguration/>"), output);
	}
	const auto fault = [&](const std::string& action, const std::string& operation, const std::string& code,
												 const std::string& detail = "") {
		BOOST_TEST_CONTEXT(operation)
		{
			const auto body = ParseReplayBody(endpoint.Replay(action, operation), "400");
			const auto& fault = body.get_child("s:Fault.s:Code");
			BOOST_CHECK_EQUAL(fault.get<std::string>("s:Value"), "s:Sender");
			BOOST_CHECK_EQUAL(fault.get<std::string>("s:Subcode.s:Value"), code);
			BOOST_CHECK_EQUAL(fault.get("s:Subcode.s:Subcode.s:Value", std::string{}), detail);
			BOOST_CHECK_EQUAL(read("<r:GetReplayConfiguration/>"), "PT90S");
		}
	};
	fault(getReplay, "<GetReplayConfiguration xmlns='urn:wrong'/>", "ter:TagMismatch");
	fault(getReplay, "<r:GetReplayConfiguration><r:Configuration/></r:GetReplayConfiguration>", "ter:InvalidArgs");
	fault(setReplay, "<r:SetReplayConfiguration xmlns:r='urn:wrong'/>", "ter:TagMismatch");
	const auto rejectConfiguration = [&](const std::string& configuration, const std::string& code,
																			 const std::string& detail = "") {
		fault(setReplay, "<r:SetReplayConfiguration>" + configuration + "</r:SetReplayConfiguration>", code, detail);
	};
	rejectConfiguration("", "ter:InvalidArgs");
	rejectConfiguration("<r:Configuration/><r:Configuration/>", "ter:InvalidArgs");
	rejectConfiguration("<Configuration/>", "ter:TagMismatch");
	rejectConfiguration("<r:Configuration/>", "ter:InvalidArgs");
	rejectConfiguration("<r:Configuration><r:SessionTimeout>PT15S</r:SessionTimeout></r:Configuration>",
			"ter:TagMismatch");
	rejectConfiguration("<r:Configuration><tt:SessionTimeout>PT15S</tt:SessionTimeout>"
			"<tt:SessionTimeout>PT20S</tt:SessionTimeout></r:Configuration>", "ter:InvalidArgs");
	rejectConfiguration("<r:Configuration><tt:SessionTimeout>PT15S</tt:SessionTimeout>"
			"<v:Extra xmlns:v='urn:vendor'/></r:Configuration>", "ter:InvalidArgVal", "ter:ConfigModify");
	fault(setReplay, ReplayConfiguration("PT5.5M"), "ter:InvalidArgs");
	for (const auto* duration : {"PT9S", "PT3601S", "PT90.5S", "P1MT90S"})
		fault(setReplay, ReplayConfiguration(duration), "ter:InvalidArgVal", "ter:ConfigModify");
}

BOOST_AUTO_TEST_CASE(replay_configuration_requires_media_read_and_actuate_access)
{
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, false, true);
	const std::string request = "<r:GetReplayConfiguration/>";
	const auto read = [&](const std::string& header) {
		const auto body = ParseReplayBody(endpoint.Replay(getReplay, request, header), "200");
		return body.get<std::string>("trp:GetReplayConfigurationResponse.trp:Configuration.tt:SessionTimeout");
	};
	const auto denied = [](const auto& response) {
		BOOST_REQUIRE_EQUAL(response->status_code, "400 Bad Request");
		pt::ptree fault;
		pt::read_xml(response->content, fault);
		const auto& code = fault.get_child("s:Envelope.s:Body.s:Fault.s:Code");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Value"), "s:Sender");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Value"), "ter:NotAuthorized");
	};
	denied(endpoint.Replay(getReplay, request));
	BOOST_CHECK_EQUAL(read(UsernameToken("u", "u1", 'A')), "PT60S");
	BOOST_REQUIRE_EQUAL(endpoint.Replay(setReplay, ReplayConfiguration("PT90S"),
			UsernameToken("o", "o1", 'B'))->status_code, "200 OK");
	denied(endpoint.Replay(setReplay, ReplayConfiguration("PT10S"), UsernameToken("u", "u1", 'C')));
	denied(endpoint.Replay(setReplay, ReplayConfiguration("PT20S")));
	BOOST_CHECK_EQUAL(read(UsernameToken("u", "u1", 'D')), "PT90S");
}

BOOST_AUTO_TEST_CASE(replay_service_capabilities_at_configured_route)
{
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, false, true);
	pt::ptree config;
	pt::read_json(endpoint.path + "/device.config", config);
	const auto& services = config.get_child("GetServices");
	const auto replay = std::ranges::find_if(services, [](const auto& entry) {
		return entry.second.template get<std::string>("namespace") == osrv::SERVICE_URI::REPLAY;
	});
	BOOST_REQUIRE(replay != services.end());
	const auto route = "/" + replay->second.get<std::string>("XAddr");
	const auto& handlers = endpoint.server->ReplayControlService()->Handlers();
	const auto handler = std::ranges::find_if(handlers, [](const auto& entry) {
		return entry->name() == "GetServiceCapabilities";
	});
	BOOST_REQUIRE(handler != handlers.end());
	BOOST_CHECK((*handler)->security_level() == osrv::auth::SECURITY_LEVELS::PRE_AUTH);

	const auto call = [&](const std::string& operation) {
		return endpoint.client->request("POST", route,
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
				"xmlns:r='http://www.onvif.org/ver10/replay/wsdl'><s:Body>" + operation + "</s:Body></s:Envelope>",
				{{"Connection", "close"}, {"Content-Type", "application/soap+xml"}});
	};
	const auto parse = [](const auto& response) {
		pt::ptree xml;
		pt::read_xml(response->content, xml);
		auto envelope = xml.get_child("s:Envelope");
		BOOST_CHECK_EQUAL(envelope.template get<std::string>("<xmlattr>.xmlns:s"),
											"http://www.w3.org/2003/05/soap-envelope");
		return envelope;
	};
	const auto checkAdvertisedRange = [&] {
		const auto response = endpoint.Call("<d:GetServices><d:IncludeCapability>true</d:IncludeCapability></d:GetServices>");
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		pt::ptree xml;
		pt::read_xml(response->content, xml);
		const auto& services = xml.get_child("s:Envelope.s:Body.tds:GetServicesResponse");
		const auto replay = std::ranges::find_if(services, [](const auto& entry) {
			return entry.second.template get<std::string>("tds:Namespace") == osrv::SERVICE_URI::REPLAY;
		});
		BOOST_REQUIRE(replay != services.end());
		BOOST_CHECK_EQUAL(replay->second.get<std::string>(
				"tds:Capabilities.trp:Capabilities.<xmlattr>.SessionTimeoutRange"), "10 3600");
	};
	checkAdvertisedRange();
	for (const auto* operation : {"<GetServiceCapabilities xmlns='http://www.onvif.org/ver10/replay/wsdl'/>",
																"<r:GetServiceCapabilities> \n </r:GetServiceCapabilities>"})
	{
		const auto response = call(operation);
		BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
		const auto envelope = parse(response);
		BOOST_CHECK_EQUAL(envelope.get<std::string>("<xmlattr>.xmlns:trp"), osrv::SERVICE_URI::REPLAY);
		const auto& result = envelope.get_child("s:Body.trp:GetServiceCapabilitiesResponse");
		BOOST_REQUIRE_EQUAL(result.size(), 1u);
		const auto& attributes = result.get_child("trp:Capabilities.<xmlattr>");
		BOOST_CHECK_EQUAL(attributes.size(), 3u);
		BOOST_CHECK_EQUAL(attributes.get<std::string>("ReversePlayback"), "false");
		BOOST_CHECK_EQUAL(attributes.get<std::string>("RTP_RTSP_TCP"), "true");
		BOOST_CHECK_EQUAL(attributes.get<std::string>("SessionTimeoutRange"), "10 3600");
		BOOST_REQUIRE_EQUAL(endpoint.Replay(setReplay, ReplayConfiguration("PT90S"))->status_code, "200 OK");
		checkAdvertisedRange();
	}

	for (const auto& [operation, subcode] : {
			 std::pair{"<GetServiceCapabilities xmlns='http://www.onvif.org/ver10/device/wsdl'/>", "ter:TagMismatch"},
			 std::pair{"<r:GetServiceCapabilities xmlns:r='urn:wrong'/>", "ter:TagMismatch"},
			 std::pair{"<r:GetServiceCapabilities><r:Unexpected/></r:GetServiceCapabilities>", "ter:InvalidArgs"},
			 std::pair{"<r:GetServiceCapabilities Unexpected='true'/>", "ter:InvalidArgs"},
			 std::pair{"<r:GetServiceCapabilities>unexpected</r:GetServiceCapabilities>", "ter:InvalidArgs"}})
	{
		const auto response = call(operation);
		BOOST_REQUIRE(response->status_code.starts_with("400 "));
		const auto envelope = parse(response);
		BOOST_CHECK_EQUAL(envelope.get<std::string>("<xmlattr>.xmlns:ter"), "http://www.onvif.org/ver10/error");
		const auto& code = envelope.get_child("s:Body.s:Fault.s:Code");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Value"), "s:Sender");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Value"), subcode);
	}
}

BOOST_AUTO_TEST_CASE(audio_output_inventory_and_capabilities_agree)
{
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, true);
	const auto& deviceIoHandlers = endpoint.server->DeviceIOService()->Handlers();
	const auto handler = std::ranges::find_if(deviceIoHandlers, [](const auto& entry) {
		return entry->name() == "GetAudioOutputs";
	});
	BOOST_REQUIRE(handler != deviceIoHandlers.end());
	BOOST_CHECK((*handler)->security_level() == osrv::auth::SECURITY_LEVELS::READ_MEDIA);
	BOOST_CHECK_EQUAL(endpoint.server->MediaProfilesManager()->AudioOutputs().size(), 1);

	for (const size_t count : {0, 2})
	{
		pt::ptree outputs;
		for (size_t i = 0; i < count; ++i)
		{
			pt::ptree output;
			output.put("token", "AudioOutput_" + std::to_string(i));
			outputs.push_back({"", output});
		}
		endpoint.server->MediaProfilesManager()->SharedConfigs()->put_child("AudioOutputs", outputs);
		auto call = [&](const std::string& path, const std::string& ns, const std::string& action,
									const std::string& parameters = "") {
			auto response = endpoint.client->request("POST", path,
					"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' xmlns:q='" + ns +
					"'><s:Body><q:" + action + ">" + parameters + "</q:" + action + "></s:Body></s:Envelope>",
					{{"Connection", "close"}, {"Content-Type", "application/soap+xml; action=\"" +
						(ns == osrv::SERVICE_URI::DEVICEIO ? "http://www.onvif.org/ver10/deviceio/wsdl" : ns) +
						"/" + action + "\""}});
			BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
			pt::ptree xml;
			pt::read_xml(response->content, xml);
			return xml.get_child("s:Envelope");
		};
		const auto io = call("/onvif/deviceio_service", osrv::SERVICE_URI::DEVICEIO, "GetAudioOutputs");
		BOOST_CHECK_EQUAL(io.get<std::string>("<xmlattr>.xmlns:tmd"), osrv::SERVICE_URI::DEVICEIO);
		const auto media = call("/onvif/media_service", osrv::SERVICE_URI::MEDIA, "GetAudioOutputs");
		BOOST_CHECK_EQUAL(media.get<std::string>("<xmlattr>.xmlns:trt"), osrv::SERVICE_URI::MEDIA);
		const auto& tokens = io.get_child("s:Body.tmd:GetAudioOutputsResponse");
		const auto& entities = media.get_child("s:Body.trt:GetAudioOutputsResponse");
		BOOST_REQUIRE_EQUAL(tokens.size(), count);
		BOOST_REQUIRE_EQUAL(entities.size(), count);
		auto entity = entities.begin();
		for (const auto& [name, token] : tokens)
		{
			BOOST_CHECK_EQUAL(name, "tmd:Token");
			BOOST_CHECK_EQUAL(entity->first, "trt:AudioOutputs");
			BOOST_CHECK_EQUAL(token.data(), entity++->second.get<std::string>("<xmlattr>.token"));
		}
		const auto caps = call("/onvif/deviceio_service", osrv::SERVICE_URI::DEVICEIO, "GetServiceCapabilities");
		BOOST_CHECK_EQUAL(caps.get<size_t>("s:Body.tmd:GetServiceCapabilitiesResponse.tmd:Capabilities.<xmlattr>.AudioOutputs"), count);
		const auto device = call("/onvif/device_service", osrv::SERVICE_URI::DEVICE, "GetCapabilities", "<q:Category>All</q:Category>");
		BOOST_CHECK_EQUAL(device.get<size_t>("s:Body.tds:GetCapabilitiesResponse.tds:Capabilities.tt:Extension.tt:DeviceIO.tt:AudioOutputs"), count);
		const auto services = call("/onvif/device_service", osrv::SERVICE_URI::DEVICE, "GetServices",
												 "<q:IncludeCapability>true</q:IncludeCapability>");
		const auto& entries = services.get_child("s:Body.tds:GetServicesResponse");
		const auto deviceIo = std::ranges::find_if(entries, [](const auto& entry) {
			return entry.second.template get<std::string>("tds:Namespace") == osrv::SERVICE_URI::DEVICEIO;
		});
		BOOST_REQUIRE(deviceIo != entries.end());
		BOOST_CHECK_EQUAL(deviceIo->second.get<size_t>("tds:Capabilities.tmd:Capabilities.<xmlattr>.AudioOutputs"), count);
	}
}

BOOST_AUTO_TEST_CASE(device_io_shares_inventory_settings_and_state_across_services)
{
	namespace fs = std::filesystem;
	struct ConfigCopy
	{
		fs::path directory = fs::temp_directory_path() /
				("osrv-device-soap-" + boost::uuids::to_string(boost::uuids::random_generator()()));
		ConfigCopy()
		{
			fs::create_directory(directory);
			for (const auto* name : {"device.config", "event.config"})
				fs::copy_file(fs::path("../../server_configs") / name, directory / name);
		}
		~ConfigCopy()
		{
			std::error_code ignored;
			fs::remove_all(directory, ignored);
		}
	} config;
	{
		osrv::device_io::Controller seed(config.directory);
		const auto running = seed.GetConfiguration();
		seed.Save(running.revision, 2, 1, running.simulation, {});
	}
	auto controller = std::make_shared<osrv::device_io::Controller>(config.directory);
	const auto initial = controller->GetConfiguration();
	const auto token = initial.relays.front().token;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, true, false, {}, controller);
	const std::string_view nonceAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::size_t nonce = 0;
	const auto user = [&] { return UsernameToken("u", "u1", nonceAlphabet.at(nonce++)); };
	const auto oper = [&] { return UsernameToken("o", "o1", nonceAlphabet.at(nonce++)); };
	const auto call = [&](bool io, std::string action, const std::string& operation,
			const std::string& header = {}, const std::string& code = "200") {
		const auto response = endpoint.client->request("POST", io ? "/onvif/deviceio_service" : "/onvif/device_service",
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
				"xmlns:d='http://www.onvif.org/ver10/device/wsdl' xmlns:i='http://www.onvif.org/ver10/deviceIO/wsdl' "
				"xmlns:t='http://www.onvif.org/ver10/schema'>" + header + "<s:Body>" + operation + "</s:Body></s:Envelope>",
				{{"Connection", "close"}, {"Content-Type", "application/soap+xml; action=\"http://www.onvif.org/ver10/" +
						std::string(io ? "deviceio" : "device") + "/wsdl/" + action + "\""}});
		return RecordingBody(response, code);
	};
	const auto caps = call(true, "GetServiceCapabilities", "<i:GetServiceCapabilities/>");
	const auto& attributes = caps.get_child("tmd:GetServiceCapabilitiesResponse.tmd:Capabilities.<xmlattr>");
	BOOST_CHECK_EQUAL(attributes.get<int>("DigitalInputs"), 2);
	BOOST_CHECK_EQUAL(attributes.get<int>("RelayOutputs"), 1);
	BOOST_CHECK(attributes.get<bool>("DigitalInputOptions"));
	const auto services = call(false, "GetServices",
			"<d:GetServices><d:IncludeCapability>true</d:IncludeCapability></d:GetServices>", user());
	const auto& entries = services.get_child("tds:GetServicesResponse");
	const auto deviceIo = std::ranges::find_if(entries, [](const auto& entry) {
		return entry.second.template get<std::string>("tds:Namespace") == osrv::SERVICE_URI::DEVICEIO;
	});
	BOOST_REQUIRE(deviceIo != entries.end());
	BOOST_CHECK(deviceIo->second.get<bool>("tds:Capabilities.tmd:Capabilities.<xmlattr>.DigitalInputOptions"));
	const auto legacy = call(false, "GetCapabilities", "<d:GetCapabilities/>");
	const auto& device = legacy.get_child("tds:GetCapabilitiesResponse.tds:Capabilities");
	BOOST_CHECK_EQUAL(device.get<int>("tt:Device.tt:IO.tt:InputConnectors"), 2);
	BOOST_CHECK_EQUAL(device.get<int>("tt:Device.tt:IO.tt:RelayOutputs"), 1);
	BOOST_CHECK_EQUAL(device.get<int>("tt:Extension.tt:DeviceIO.tt:RelayOutputs"), 1);

	const auto inputs = call(true, "GetDigitalInputs", "<i:GetDigitalInputs/>", user());
	BOOST_CHECK_EQUAL(inputs.get_child("tmd:GetDigitalInputsResponse").size(), 2);
	const auto denied = call(true, "GetDigitalInputs", "<i:GetDigitalInputs/>", {}, "400");
	BOOST_CHECK_EQUAL(denied.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:NotAuthorized");

	const std::string inputOptions = "GetDigitalInputConfigurationOptions";
	const auto queryInput = [&](const std::string& args, const std::string& status = "200") {
		return call(true, inputOptions, "<i:" + inputOptions + ">" + args + "</i:" + inputOptions + ">", user(), status);
	};
	const auto checkIdleState = [](const pt::ptree& response) {
		const auto& options = response.get_child("tmd:GetDigitalInputConfigurationOptionsResponse");
		BOOST_REQUIRE_EQUAL(options.size(), 1);
		const auto& states = options.get_child("tmd:DigitalInputOptions");
		BOOST_REQUIRE_EQUAL(states.size(), 2);
		auto state = states.begin();
		BOOST_CHECK_EQUAL(state->first, "tmd:IdleState");
		BOOST_CHECK_EQUAL(state++->second.data(), "open");
		BOOST_CHECK_EQUAL(state->first, "tmd:IdleState");
		BOOST_CHECK_EQUAL(state->second.data(), "closed");
	};
	const auto checkNoConfig = [](const pt::ptree& response) {
		const auto& code = response.get_child("s:Fault.s:Code");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Value"), "s:Sender");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Value"), "ter:InvalidArgVal");
		BOOST_CHECK_EQUAL(code.get<std::string>("s:Subcode.s:Subcode.s:Value"), "ter:NoConfig");
	};
	const auto inputToken = "<i:Token>" + initial.inputs.front().token + "</i:Token>";
	checkIdleState(queryInput(inputToken));
	checkIdleState(queryInput(""));
	checkNoConfig(queryInput("<i:Token/>", "400"));
	checkNoConfig(queryInput("<i:Token>missing-input</i:Token>", "400"));
	for (const auto& [args, subcode] : {std::pair{inputToken + inputToken, "ter:InvalidArgs"},
			 std::pair{std::string{"<t:Token>digital_input0</t:Token>"}, "ter:TagMismatch"},
			 std::pair{"<i:Token>" + std::string(65, 'x') + "</i:Token>", "ter:InvalidArgs"}})
	{
		const auto response = queryInput(args, "400");
		BOOST_CHECK_EQUAL(response.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), subcode);
	}

	const auto options = call(true, "GetRelayOutputOptions", "<i:GetRelayOutputOptions/>");
	const auto& option = options.get_child("tmd:GetRelayOutputOptionsResponse.tmd:RelayOutputOptions");
	BOOST_CHECK_EQUAL(option.get<std::string>("<xmlattr>.token"), token);
	const auto settings = call(true, "SetRelayOutputSettings",
			"<i:SetRelayOutputSettings><i:RelayOutput token='" + token + "'><t:Properties><t:Mode>Monostable</t:Mode>"
			"<t:DelayTime>PT1.5S</t:DelayTime><t:IdleState>closed</t:IdleState>"
			"</t:Properties></i:RelayOutput></i:SetRelayOutputSettings>", oper());
	BOOST_CHECK(settings.get_child("tmd:SetRelayOutputSettingsResponse").empty());

	const auto read = [&](bool io) {
		const auto response = call(io, "GetRelayOutputs", "<d:GetRelayOutputs/>", user());
		return response.get_child("tds:GetRelayOutputsResponse.tds:RelayOutputs");
	};
	BOOST_CHECK(read(true) == read(false));
	const auto properties = read(false).get_child("tt:Properties");
	auto field = properties.begin();
	BOOST_REQUIRE_EQUAL(properties.size(), 3);
	BOOST_CHECK_EQUAL(field++->first, "tt:Mode");
	BOOST_CHECK_EQUAL(field++->first, "tt:DelayTime");
	BOOST_CHECK_EQUAL(field++->first, "tt:IdleState");
	BOOST_CHECK_EQUAL(properties.get<std::string>("tt:DelayTime"), "PT1.5S");
	BOOST_CHECK_EQUAL(properties.get<std::string>("tt:IdleState"), "closed");
	BOOST_CHECK(controller->GetSnapshot()->relays[0].closed);

	const auto actuate = [&](const std::string& relay, const std::string& logical) {
		return "<d:SetRelayOutputState><d:RelayOutputToken>" + relay + "</d:RelayOutputToken><d:LogicalState>" +
				logical + "</d:LogicalState></d:SetRelayOutputState>";
	};
	const auto set = call(false, "SetRelayOutputState", actuate(token, "active"), oper());
	BOOST_CHECK(set.get_child("tds:SetRelayOutputStateResponse").empty());
	BOOST_CHECK(!controller->GetSnapshot()->relays[0].closed);
	const auto fault = call(true, "SetRelayOutputState", actuate("missing", "inactive"), oper(), "400");
	BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:RelayToken");
	call(true, "WrongAction", actuate(token, "inactive"), oper(), "400");
	call(true, "SetRelayOutputState", "<i:SetRelayOutputState/>", oper(), "400");
	call(true, "SetRelayOutputState", actuate(token, "inactive"), user(), "400");
	BOOST_CHECK(controller->GetSnapshot()->relays[0].active);
	BOOST_CHECK_EQUAL(controller->GetConfiguration().revision, initial.revision + 1);
	call(true, "SetRelayOutputState", actuate(token, "inactive"), oper());
	BOOST_CHECK(controller->GetSnapshot()->relays[0].closed);

	const auto setSettings = [&](const std::string& delay) {
		return "<d:SetRelayOutputSettings><d:RelayOutputToken>" + token + "</d:RelayOutputToken><d:Properties>"
				"<t:Mode>Monostable</t:Mode><t:DelayTime>" + delay + "</t:DelayTime><t:IdleState>open</t:IdleState>"
				"</d:Properties></d:SetRelayOutputSettings>";
	};
	const auto invalid = call(false, "SetRelayOutputSettings", setSettings("PT121S"), oper(), "400");
	BOOST_CHECK_EQUAL(invalid.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:ModeError");
	BOOST_CHECK_EQUAL(controller->GetConfiguration().revision, initial.revision + 1);
	BOOST_CHECK(controller->GetSnapshot()->relays[0].closed);
	call(false, "SetRelayOutputSettings", setSettings("PT0.5S"), oper());
	const auto configured = read(true).get_child("tt:Properties");
	BOOST_CHECK_EQUAL(configured.get<std::string>("tt:DelayTime"), "PT0.5S");
	BOOST_CHECK_EQUAL(configured.get<std::string>("tt:IdleState"), "open");
	BOOST_CHECK(!controller->GetSnapshot()->relays[0].closed);

	const std::string setInputsOperation = "SetDigitalInputConfigurations";
	const auto setInputs = [&](const std::string& elements, const std::string& header,
			const std::string& status = "200") {
		return call(true, setInputsOperation, "<i:" + setInputsOperation + ">" + elements +
				"</i:" + setInputsOperation + ">", header, status);
	};
	const auto inputSettings = [](const std::string& token, const std::string& idle) {
		return "<i:DigitalInputs token='" + token + "'" + idle + "/>";
	};
	const auto& first = initial.inputs[0].token;
	const auto& second = initial.inputs[1].token;
	const auto closed = inputSettings(first, " IdleState='closed'");
	const auto open = inputSettings(first, " IdleState='open'");
	const auto secondClosed = inputSettings(second, " IdleState='closed'");
	const auto deniedSetting = setInputs(closed, user(), "400");
	BOOST_CHECK_EQUAL(deniedSetting.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:NotAuthorized");
	const auto savedInputs = setInputs(closed + secondClosed, oper());
	BOOST_CHECK(savedInputs.get_child("tmd:SetDigitalInputConfigurationsResponse").empty());
	setInputs(open + inputSettings(second, ""), oper());
	const auto readInputs = call(true, "GetDigitalInputs", "<i:GetDigitalInputs/>", user());
	std::map<std::string, std::string> idleStates;
	for (const auto& [element, input] : readInputs.get_child("tmd:GetDigitalInputsResponse"))
	{
		BOOST_CHECK_EQUAL(element, "tmd:DigitalInputs");
		idleStates.emplace(input.get<std::string>("<xmlattr>.token"), input.get<std::string>("<xmlattr>.IdleState"));
	}
	BOOST_CHECK_EQUAL(idleStates.at(first), "open");
	BOOST_CHECK_EQUAL(idleStates.at(second), "closed");
	const auto committed = controller->GetSnapshot();
	checkNoConfig(setInputs(closed + inputSettings("missing-input", ""), oper(), "400"));
	for (const auto& invalid : {inputSettings(second, " IdleState='active'"), closed})
	{
		const auto fault = setInputs(closed + invalid, oper(), "400");
		BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgVal");
		BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:SettingsInvalid");
		BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Detail.tmd:Token"), invalid == closed ? first : second);
	}
	const auto empty = setInputs("", oper(), "400");
	BOOST_CHECK_EQUAL(empty.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgs");
	BOOST_CHECK(controller->GetSnapshot() == committed);

	const auto running = controller->GetConfiguration();
	controller->Save(running.revision, 0, running.pendingRelays, running.simulation, {});
	checkIdleState(queryInput(inputToken));
	auto restarted = std::make_shared<osrv::device_io::Controller>(config.directory);
	BOOST_REQUIRE(restarted->GetSnapshot()->inputs.empty());
	DeviceEndpoint restartedEndpoint({}, osrv::AUTH_SCHEME::NONE, true, false, {}, restarted);
	const auto queryAfterRestart = [&](const std::string& args, const std::string& status) {
		return RecordingBody(restartedEndpoint.client->request("POST", "/onvif/deviceio_service",
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
				"xmlns:i='http://www.onvif.org/ver10/deviceIO/wsdl'><s:Body><i:" + inputOptions + ">" + args +
				"</i:" + inputOptions + "></s:Body></s:Envelope>",
				{{"Connection", "close"}, {"Content-Type", "application/soap+xml"}}), status);
	};
	checkIdleState(queryAfterRestart("", "200"));
	checkNoConfig(queryAfterRestart(inputToken, "400"));
}

BOOST_AUTO_TEST_CASE(device_io_digital_input_configuration_accepts_digest_without_action)
{
	auto controller = std::make_shared<osrv::device_io::Controller>("../../server_configs");
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::DIGEST, true, false, {}, controller);
	const std::string path = "/onvif/deviceio_service";
	const auto getOptions = "<GetDigitalInputConfigurationOptions xmlns='http://www.onvif.org/ver10/deviceIO/wsdl'>"
			"<Token>digital_input0</Token></GetDigitalInputConfigurationOptions>";
	const auto setInput = "<SetDigitalInputConfigurations xmlns='http://www.onvif.org/ver10/deviceIO/wsdl'>"
			"<DigitalInputs token='digital_input0' IdleState='open'/></SetDigitalInputConfigurations>";
	const auto send = [&](const std::string& operation, const std::string& authorization = {}) {
		SimpleWeb::CaseInsensitiveMultimap headers{
				{"Connection", "close"}, {"Content-Type", "application/soap+xml; charset=utf-8"}};
		if (!authorization.empty())
			headers.emplace("Authorization", authorization);
		return endpoint.client->request("POST", path,
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope'><s:Body>" + operation +
				"</s:Body></s:Envelope>", headers);
	};
	const auto challenge = send(setInput);
	BOOST_REQUIRE(challenge->status_code.starts_with("401 "));
	const auto challenges = challenge->header.equal_range("WWW-Authenticate");
	const auto md5 = std::find_if(challenges.first, challenges.second, [](const auto& header) {
		return header.second.starts_with("Digest algorithm=MD5,");
	});
	BOOST_REQUIRE(md5 != challenges.second);
	const auto parameters = utility::digest::extract_DA(md5->second);
	BOOST_REQUIRE(!parameters.nonce.empty());
	BOOST_REQUIRE(!parameters.realm.empty());

	const auto hash = [](const std::string& input) {
		unsigned char digest[EVP_MAX_MD_SIZE];
		unsigned int size = 0;
		BOOST_REQUIRE_EQUAL(EVP_Digest(input.data(), input.size(), digest, &size, EVP_md5(), nullptr), 1);
		std::string output;
		boost::algorithm::hex_lower(digest, digest + size, std::back_inserter(output));
		return output;
	};
	const auto authorize = [&](const std::string& password, const std::string& nonceCount) {
		const auto response = hash(hash("a:" + parameters.realm + ":" + password) +
				":" + parameters.nonce + ":" + nonceCount + ":test-client:auth:" + hash("POST:" + path));
		return "Digest username=\"a\",realm=\"" + parameters.realm + "\",qop=auth,algorithm=MD5,uri=\"" + path +
				"\",nonce=\"" + parameters.nonce + "\",nc=" + nonceCount +
				",cnonce=\"test-client\",response=\"" + response + "\"";
	};
	const auto invalid = send(setInput, authorize("incorrect-password", "00000001"));
	BOOST_CHECK(invalid->status_code.starts_with("401 "));
	BOOST_CHECK_GT(invalid->header.count("WWW-Authenticate"), 0u);
	const auto success = RecordingBody(send(getOptions, authorize("a1", "00000001")), "200");
	BOOST_CHECK_EQUAL(success.get<std::string>(
			"tmd:GetDigitalInputConfigurationOptionsResponse.tmd:DigitalInputOptions.tmd:IdleState"), "open");
	const auto configured = RecordingBody(send(setInput, authorize("a1", "00000002")), "200");
	BOOST_CHECK(configured.get_child("tmd:SetDigitalInputConfigurationsResponse").empty());
}

BOOST_AUTO_TEST_CASE(media_video_source_configuration_reads_use_the_active_catalog)
{
	pt::ptree saved;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, true);
	auto& manager = *endpoint.server->MediaProfilesManager();
	{
		const auto lock = manager.Lock();
		auto catalog = manager.ReaderWriter()->ConfigsTree();
		auto& sources = catalog.get_child("VideoSource");
		BOOST_REQUIRE(!sources.empty());
		auto unused = sources.front().second;
		unused.put("token", "UnusedVideoSourceConfig");
		sources.push_back({"", unused});
		manager.ReaderWriter()->UseSnapshot(catalog, [&](const pt::ptree& snapshot) { saved = snapshot; });
	}

	const auto call = [&](const std::string& operation, const std::string& fields = "",
			const std::string& status = "200") {
		const auto response = endpoint.client->request("POST", "/onvif/media_service",
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope'><s:Body><" + operation +
				" xmlns='" + osrv::SERVICE_URI::MEDIA + "'>" + fields + "</" + operation + "></s:Body></s:Envelope>",
				{{"Connection", "close"}, {"Content-Type", "application/soap+xml; charset=utf-8"}});
		BOOST_REQUIRE(response->status_code.starts_with(status + " "));
		pt::ptree xml;
		pt::read_xml(response->content, xml);
		BOOST_CHECK_EQUAL(xml.get<std::string>("s:Envelope.<xmlattr>.xmlns:trt"), osrv::SERVICE_URI::MEDIA);
		return xml.get_child("s:Envelope.s:Body");
	};
	const auto list = [&] {
		return call("GetVideoSourceConfigurations").get_child("trt:GetVideoSourceConfigurationsResponse");
	};
	const auto lookup = [&](const std::string& token) {
		return call("GetVideoSourceConfiguration", "<ConfigurationToken>" + token + "</ConfigurationToken>")
				.get_child("trt:GetVideoSourceConfigurationResponse.trt:Configuration");
	};

	const auto initial = list();
	BOOST_REQUIRE_EQUAL(initial.size(), 2u);
	std::map<std::string, int> counts;
	for (const auto& [element, entry] : initial)
	{
		BOOST_CHECK_EQUAL(element, "trt:Configurations");
		const auto token = entry.get<std::string>("<xmlattr>.token");
		BOOST_CHECK(counts.emplace(token, entry.get<int>("tt:UseCount")).second);
		BOOST_CHECK_EQUAL(entry.get<std::string>("tt:SourceToken"), "VideoSource0");
		const auto& bounds = entry.get_child("tt:Bounds.<xmlattr>");
		BOOST_CHECK_EQUAL(bounds.get<int>("x"), 0);
		BOOST_CHECK_EQUAL(bounds.get<int>("y"), 0);
		BOOST_CHECK_EQUAL(bounds.get<int>("width"), 1280);
		BOOST_CHECK_EQUAL(bounds.get<int>("height"), 720);
		BOOST_CHECK(lookup(token) == entry);
	}
	BOOST_CHECK_EQUAL(counts.at("VideoSrcConfigToken0"), 2);
	BOOST_CHECK_EQUAL(counts.at("UnusedVideoSourceConfig"), 0);

	call("AddVideoSourceConfiguration",
			"<ProfileToken>ProfileToken1</ProfileToken><ConfigurationToken>UnusedVideoSourceConfig</ConfigurationToken>");
	{
		const auto lock = manager.Lock();
		BOOST_REQUIRE_EQUAL(saved.get_child("MediaProfiles").back().second.get<std::string>("VideoSource"),
				"UnusedVideoSourceConfig");
	}
	for (const auto& [_, entry] : list())
	{
		BOOST_CHECK_EQUAL(entry.get<int>("tt:UseCount"), 1);
		BOOST_CHECK(lookup(entry.get<std::string>("<xmlattr>.token")) == entry);
	}

	const auto fault = call("GetVideoSourceConfiguration", "<ConfigurationToken>unknown</ConfigurationToken>", "400");
	BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Value"), "s:Sender");
	BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgVal");
	BOOST_CHECK_EQUAL(fault.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:NoConfig");
	const auto missing = call("GetVideoSourceConfiguration", "", "400");
	BOOST_CHECK_EQUAL(missing.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:WellFormed");

	{
		const auto lock = manager.Lock();
		manager.ReaderWriter()->ConfigsTree().get_child("VideoSource").clear();
	}
	BOOST_CHECK(list().empty());
}

namespace
{
struct MediaSourceTopology
{
	const std::filesystem::path path = std::filesystem::temp_directory_path() /
			("onvif-media-source-" + boost::uuids::to_string(boost::uuids::random_generator()()) + ".config");

	~MediaSourceTopology()
	{
		std::error_code ignored;
		std::filesystem::remove(path, ignored);
	}

	void Write(const pt::ptree& document) const
	{
		std::ofstream out(path);
		out << utility::media::ChannelConfigJson(document);
		BOOST_REQUIRE(out.good());
	}

	pt::ptree Read() const
	{
		pt::ptree document;
		pt::read_json(path.string(), document);
		return document;
	}
};

pt::ptree MediaSourceCall(DeviceEndpoint& endpoint, const std::string& operation, const std::string& fields = "",
		const std::string& status = "200", const std::string& security = "")
{
	return RecordingBody(endpoint.client->request("POST", "/onvif/media_service",
			"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' xmlns:tt='http://www.onvif.org/ver10/schema'>"
			+ security + "<s:Body><" + operation + " xmlns='" + osrv::SERVICE_URI::MEDIA + "'>" + fields + "</" +
			operation + "></s:Body></s:Envelope>",
			{{"Connection", "close"}, {"Content-Type", "application/soap+xml; charset=utf-8"}}), status);
}
} // namespace

BOOST_AUTO_TEST_CASE(media_video_source_options_use_the_selected_configuration_and_profile)
{
	MediaSourceTopology topology;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, true);
	pt::ptree document;
	pt::read_json(endpoint.path + "/channels.config", document);
	auto& channels = document.get_child("channels");
	auto second = channels.front().second;
	second.put("token", "Channel1");
	second.put("audioOutput.mode", "disabled");
	second.put("videoSource.token", "VideoSource1");
	second.put("videoSource.width", 640);
	auto& media = second.get_child("media");
	for (const auto* catalog : {"AudioSources", "AudioSource", "AudioEncoder", "PTZ", "PTZConfigurationOptions",
			"MediaProfiles"})
		media.put_child(catalog, {});
	for (const auto* catalog : {"VideoEncoder", "VideoEncoderConfigurations"})
	{
		auto& encoders = media.get_child(catalog);
		auto encoder = encoders.front().second;
		encoder.put("token", "SecondEncoder");
		encoders.clear();
		encoders.push_back({"", encoder});
	}
	for (const auto* catalog : {"AudioOutput", "AudioDecoder", "Metadata", "Analytics"})
		media.erase(catalog);
	auto& source = media.get_child("VideoSource").front().second;
	source.put("token", "SecondConfig");
	source.put("SourceToken", "VideoSource1");
	source.put("Bounds.width", 640);
	source.put_child("CompatiblePtzNodes", {});
	source.erase("CompatibleAnalyticsConfigurations");
	pt::ptree unattached;
	unattached.put("token", "UnattachedProfile");
	unattached.put("Name", "Unattached profile");
	unattached.put("fixed", "false");
	media.get_child("MediaProfiles").push_back({"", unattached});
	channels.push_back({"", second});
	topology.Write(document);
	{
		auto& manager = *endpoint.server->MediaProfilesManager();
		const auto lock = manager.Lock();
		manager.ActivateTopology(topology.path.string());
	}

	const auto options = [&](const std::string& selectors) {
		const auto body = MediaSourceCall(endpoint, "GetVideoSourceConfigurationOptions", selectors);
		const auto& response = body.get_child("trt:GetVideoSourceConfigurationOptionsResponse");
		BOOST_REQUIRE_EQUAL(response.size(), 1u);
		return response.get_child("trt:Options");
	};
	const auto check = [](const pt::ptree& result, int minWidth, int maxWidth, const std::set<std::string>& sources) {
		const auto& bounds = result.get_child("tt:BoundsRange");
		BOOST_CHECK_EQUAL(bounds.get<int>("tt:WidthRange.tt:Min"), minWidth);
		BOOST_CHECK_EQUAL(bounds.get<int>("tt:WidthRange.tt:Max"), maxWidth);
		for (const auto& [range, value] : {std::pair{"XRange", 0}, {"YRange", 0}, {"HeightRange", 720}})
		{
			BOOST_CHECK_EQUAL(bounds.get<int>(std::string("tt:") + range + ".tt:Min"), value);
			BOOST_CHECK_EQUAL(bounds.get<int>(std::string("tt:") + range + ".tt:Max"), value);
		}
		std::set<std::string> tokens;
		for (const auto& [key, node] : result)
			if (key == "tt:VideoSourceTokensAvailable")
				BOOST_CHECK(tokens.insert(node.data()).second);
		BOOST_CHECK(tokens == sources);
	};
	const std::string configuration = "<ConfigurationToken>VideoSrcConfigToken0</ConfigurationToken>";
	const std::string profile = "<ProfileToken>ProfileToken0</ProfileToken>";
	check(options(""), 640, 1280, {"VideoSource0", "VideoSource1"});
	check(options(configuration), 1280, 1280, {"VideoSource0"});
	check(options(profile), 1280, 1280, {"VideoSource0"});
	check(options(configuration + profile), 1280, 1280, {"VideoSource0"});
	check(options("<ProfileToken>UnattachedProfile</ProfileToken>"), 640, 640, {"VideoSource1"});
	for (const auto& [fields, fault] : {
			std::pair{std::string("<ConfigurationToken>unknown</ConfigurationToken>"), "ter:NoConfig"},
			{std::string("<ProfileToken>unknown</ProfileToken>"), "ter:NoProfile"},
			{"<ConfigurationToken>SecondConfig</ConfigurationToken>" + profile, "ter:IncompatibleConfiguration"}})
	{
		const auto body = MediaSourceCall(endpoint, "GetVideoSourceConfigurationOptions", fields, "400");
		BOOST_CHECK_EQUAL(body.get<std::string>("s:Fault.s:Code.s:Subcode.s:Value"), "ter:InvalidArgVal");
		BOOST_CHECK_EQUAL(body.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), fault);
	}
}

BOOST_AUTO_TEST_CASE(media_video_source_set_persists_names_and_rolls_back_failed_writes)
{
	MediaSourceTopology topology;
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, true);
	std::filesystem::copy_file(endpoint.path + "/channels.config", topology.path);
	auto& manager = *endpoint.server->MediaProfilesManager();
	{
		const auto lock = manager.Lock();
		manager.ActivateTopology(topology.path.string());
	}
	const std::string write = "SetVideoSourceConfiguration";
	const auto fields = [](const std::string& name, const std::string& width = "1280",
			const std::string& token = "VideoSrcConfigToken0") {
		return "<Configuration token='" + token + "' ViewMode='Original'><tt:Name>" + name +
				"</tt:Name><tt:UseCount>99</tt:UseCount><tt:SourceToken>VideoSource0</tt:SourceToken>"
				"<tt:Bounds x='0' y='0' width='" + width + "' height='720'/></Configuration>";
	};
	char nonce = 'a';
	const auto set = [&](const std::string& request, const std::string& status = "200", bool canWrite = true) {
		return MediaSourceCall(endpoint, write, request, status,
				canWrite ? UsernameToken("a", "a1", nonce++) : UsernameToken("u", "u1", nonce++));
	};
	const auto savedName = [](const pt::ptree& tree) {
		return tree.get_child("channels").front().second.get_child("media.VideoSource").front().second.get<std::string>("Name");
	};
	const std::string persist = "<ForcePersistence>true</ForcePersistence>";
	BOOST_CHECK(set(fields("New source") + persist).get_child("trt:SetVideoSourceConfigurationResponse").empty());
	BOOST_CHECK_EQUAL(savedName(topology.Read()), "New source");
	BOOST_CHECK(set(fields("Persist false") + "<ForcePersistence>false</ForcePersistence>")
			.get_child("trt:SetVideoSourceConfigurationResponse").empty());
	BOOST_CHECK_EQUAL(savedName(topology.Read()), "Persist false");
	const auto read = [&] {
		return MediaSourceCall(endpoint, "GetVideoSourceConfiguration",
				"<ConfigurationToken>VideoSrcConfigToken0</ConfigurationToken>", "200", UsernameToken("u", "u1", nonce++))
				.get_child("trt:GetVideoSourceConfigurationResponse.trt:Configuration");
	};
	BOOST_CHECK_EQUAL(read().get<std::string>("tt:Name"), "Persist false");
	BOOST_CHECK_EQUAL(read().get<int>("tt:UseCount"), 2);
	for (const auto& [request, expectedFault] : {
			std::pair{fields("Denied") + persist, "ter:NotAuthorized"},
			{fields("Missing"), "ter:InvalidArgs"},
			{fields("Malformed") + "<ForcePersistence>yes</ForcePersistence>", "ter:InvalidArgs"},
			{fields("Unknown", "1280", "unknown") + persist, "ter:NoConfig"},
			{fields("Crop", "640") + persist, "ter:ConfigModify"}})
	{
		const auto fault = set(request, "400", std::string_view(expectedFault) != "ter:NotAuthorized")
				.get_child("s:Fault.s:Code.s:Subcode");
		const auto code = fault.get("s:Subcode.s:Value", fault.get<std::string>("s:Value"));
		BOOST_CHECK_EQUAL(code, expectedFault);
	}
	const auto committed = topology.Read();
	{
		const auto lock = manager.Lock();
		manager.ReaderWriter()->BeforePublish([] { throw std::runtime_error("Simulated save failure"); });
	}
	const auto failed = set(fields("Failed save") + persist, "500");
	BOOST_CHECK_EQUAL(failed.get<std::string>("s:Fault.s:Code.s:Value"), "s:Receiver");
	BOOST_CHECK(topology.Read() == committed);
	BOOST_CHECK_EQUAL(read().get<std::string>("tt:Name"), "Persist false");
	{
		const auto lock = manager.Lock();
		manager.ReaderWriter()->BeforePublish({});
	}
	auto draft = committed;
	draft.get_child("channels").front().second.get_child("media.VideoSource").front().second.put("Name", "Staged name");
	topology.Write(draft);
	const auto conflict = set(fields("Conflicting update") + persist, "500");
	BOOST_CHECK_EQUAL(conflict.get<std::string>("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value"), "ter:ConfigurationConflict");
	BOOST_CHECK_EQUAL(read().get<std::string>("tt:Name"), "Persist false");
	BOOST_CHECK_EQUAL(savedName(topology.Read()), "Staged name");
}

BOOST_AUTO_TEST_CASE(audio_encoder_profile_options_follow_the_attached_encoder)
{
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::NONE, true);
	auto& manager = *endpoint.server->MediaProfilesManager();
	{
		const auto lock = manager.Lock();
		manager.ActivateTopology(endpoint.path + "/channels.config");
	}
	for (const bool media2 : {false, true})
	{
		const auto& ns = media2 ? osrv::SERVICE_URI::MEDIA2 : osrv::SERVICE_URI::MEDIA;
		const auto prefix = std::string(media2 ? "tr2:" : "trt:");
		auto encodings = [&](const std::string& selectors) {
			auto response = endpoint.client->request("POST", media2 ? "/onvif/media2_service" : "/onvif/media_service",
					"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' xmlns:m='" + ns +
					"'><s:Body><m:GetAudioEncoderConfigurationOptions>" + selectors +
					"</m:GetAudioEncoderConfigurationOptions></s:Body></s:Envelope>", {{"Connection", "close"}});
			BOOST_REQUIRE_EQUAL(response->status_code, "200 OK");
			pt::ptree xml;
			pt::read_xml(response->content, xml);
			const auto& body = xml.get_child("s:Envelope.s:Body." + prefix + "GetAudioEncoderConfigurationOptionsResponse");
			const auto& options = media2 ? body : body.get_child("trt:Options");
			std::set<std::string> result;
			for (const auto& [_, option] : options)
				result.insert(option.get<std::string>("tt:Encoding"));
			return result;
		};
		const auto all = media2 ? std::set<std::string>{"PCMU", "PCMA", "G726"} : std::set<std::string>{"G711", "G726"};
		const std::string attached = "<m:ProfileToken>ProfileToken0</m:ProfileToken>";
		const std::string explicitEncoder = "<m:ConfigurationToken>AudioEnc_G726_Channel0</m:ConfigurationToken>";
		BOOST_CHECK(encodings(attached) == std::set<std::string>{media2 ? "PCMU" : "G711"});
		BOOST_CHECK(encodings("<m:ProfileToken>ProfileToken1</m:ProfileToken>") == all);
		BOOST_CHECK(encodings(explicitEncoder + attached) == std::set<std::string>{"G726"});
		BOOST_CHECK(encodings("") == all);
	}
}

BOOST_AUTO_TEST_CASE(audio_backchannel_operations_require_media_access)
{
	DeviceEndpoint endpoint({}, osrv::AUTH_SCHEME::WSS, true);
	for (const auto& [service, path, ns] : {
			std::tuple{endpoint.server->MediaService(), "/onvif/media_service", osrv::SERVICE_URI::MEDIA},
			std::tuple{endpoint.server->Media2Service(), "/onvif/media2_service", osrv::SERVICE_URI::MEDIA2}})
	{
		for (const std::string operation : {"GetAudioOutputConfigurations", "SetAudioDecoderConfiguration"})
		{
			const auto& handlers = service->Handlers();
			const auto handler = std::ranges::find_if(handlers, [&](const auto& entry) { return entry->name() == operation; });
			BOOST_REQUIRE(handler != handlers.end());
			BOOST_CHECK((*handler)->security_level() == (operation.starts_with("Get") ? osrv::auth::SECURITY_LEVELS::READ_MEDIA
																									: osrv::auth::SECURITY_LEVELS::ACTUATE));
			const std::string body = "<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' xmlns:q='" + ns +
					"'><s:Body><q:" + operation + "/></s:Body></s:Envelope>";
			const auto response = endpoint.client->request("POST", path, body, {{"Connection", "close"}});
			BOOST_CHECK_EQUAL(response->status_code, "400 Bad Request");
			BOOST_CHECK_NE(response->content.string().find("ter:NotAuthorized"), std::string::npos);
		}
	}
}

BOOST_AUTO_TEST_CASE(system_reboot_response_validation_and_access_class)
{
	std::atomic_uint reboots{0};
	DeviceEndpoint endpoint([&] { ++reboots; });
	for (const auto& handler : endpoint.server->DeviceService()->Handlers())
		if (handler->name() == "SystemReboot")
			BOOST_CHECK(handler->security_level() == osrv::auth::SECURITY_LEVELS::UNRECOVERABLE);
	for (const auto& request : {"<d:SystemReboot><d:Unexpected/></d:SystemReboot>", "<d:SystemReboot unexpected='true'/>",
															"<d:SystemReboot>unexpected</d:SystemReboot>",
			"<d:SystemReboot/><d:SystemReboot/>"})
	{
		auto response = endpoint.Call(request);
		BOOST_TEST(response->status_code == "400 Bad Request");
		BOOST_TEST(response->content.string().find("ter:InvalidArgVal") != std::string::npos);
	}
	BOOST_TEST(endpoint.Call("<d:SystemReboot/>", "urn:wrong")->status_code == "400 Bad Request");
	BOOST_TEST(reboots.load() == 0u);
	auto response = endpoint.Call();
	BOOST_TEST(response->status_code == "200 OK");
	pt::ptree xml;
	pt::read_xml(response->content, xml);
	BOOST_TEST(xml.get<std::string>("s:Envelope.<xmlattr>.xmlns:tds") == osrv::SERVICE_URI::DEVICE);
	BOOST_TEST(xml.get<std::string>("s:Envelope.s:Body.tds:SystemRebootResponse.tds:Message") ==
						 "Application is rebooting");
	BOOST_TEST(xml.get_child("s:Envelope.s:Body.tds:SystemRebootResponse").size() == 1u);
	// A subsequent request is processed after the send completion callback.
	BOOST_TEST(endpoint.Call("<d:SystemReboot/>", "urn:wrong")->status_code == "400 Bad Request");
	BOOST_TEST(reboots.load() == 1u);
	BOOST_TEST(endpoint.Call("<SystemReboot xmlns='http://www.onvif.org/ver10/device/wsdl'/>")->status_code == "200 OK");
}

BOOST_AUTO_TEST_CASE(system_reboot_unavailable_returns_soap_fault)
{
	DeviceEndpoint endpoint;
	auto response = endpoint.Call();
	BOOST_TEST(response->status_code == "500 Internal Server Error");
	pt::ptree xml;
	pt::read_xml(response->content, xml);
	BOOST_TEST(xml.get<std::string>("s:Envelope.s:Body.s:Fault.s:Code.s:Subcode.s:Value") == "ter:ActionNotSupported");
}

BOOST_AUTO_TEST_CASE(system_reboot_failure_keeps_endpoint_available_for_retry)
{
	std::atomic_uint attempts{0};
	DeviceEndpoint endpoint([&] {
		++attempts;
		throw std::runtime_error("Simulated exec failure");
	});
	BOOST_TEST(endpoint.Call()->status_code == "200 OK");
	BOOST_TEST(endpoint.Call()->status_code == "200 OK");
	BOOST_TEST(endpoint.Call("<d:SystemReboot/>", "urn:wrong")->status_code == "400 Bad Request");
	BOOST_TEST(attempts.load() == 2u);
}

BOOST_AUTO_TEST_CASE(authorization_prevents_reboot_side_effects_before_handler_execution)
{
	std::atomic_uint reboots{0};
	DeviceEndpoint endpoint([&] { ++reboots; }, osrv::AUTH_SCHEME::WSS);
	auto call = [&](const std::string& login, const std::string& password, char nonce, const std::string& operation) {
		return endpoint.client->request(
				"POST", "/onvif/device_service",
				"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
				"xmlns:d='http://www.onvif.org/ver10/device/wsdl'>" + UsernameToken(login, password, nonce) +
						"<s:Body><d:" + operation + "/></s:Body></s:Envelope>",
				{{"Connection", "close"}});
	};
	char nonce = 'A';
	for (const auto& [login, password] : {std::pair{"u", "u1"}, {"o", "o1"}})
	{
		BOOST_TEST(call(login, password, nonce++, "GetDeviceInformation")->status_code == "200 OK");
		BOOST_TEST(call(login, password, nonce++, "GetNetworkProtocols")->status_code == "200 OK");
		auto response = call(login, password, nonce++, "SystemReboot");
		BOOST_TEST(response->status_code == "400 Bad Request");
		BOOST_TEST(response->header.count("WWW-Authenticate") == 0u);
		pt::ptree fault;
		pt::read_xml(response->content, fault);
		BOOST_TEST(fault.get<std::string>("s:Envelope.s:Body.s:Fault.s:Code.s:Value") == "s:Sender");
		BOOST_TEST(fault.get<std::string>("s:Envelope.s:Body.s:Fault.s:Code.s:Subcode.s:Value") == "ter:NotAuthorized");
		BOOST_TEST(reboots.load() == 0u);
	}
	BOOST_TEST(call("a", "a1", nonce++, "SystemReboot")->status_code == "200 OK");
	// The next request runs after response completion, when a permitted reboot invokes its callback.
	BOOST_TEST(call("u", "u1", nonce++, "GetDeviceInformation")->status_code == "200 OK");
	BOOST_TEST(reboots.load() == 1u);
}

BOOST_AUTO_TEST_CASE(network_protocols_reports_listener_configuration_and_access_class)
{
	DeviceEndpoint endpoint;
	auto config = endpoint.server->GetServerConfigs();
	config->http_port_ = "18080";
	config->https_port_ = "18443";
	config->rtsp_port_ = "18554";
	config->advertised_http_port_ = 28080;
	config->advertised_https_port_ = 28443;
	config->advertised_rtsp_port_ = 28554;
	config->enabled_http_port_forwarding = config->enabled_rtsp_port_forwarding = true;
	config->forwarded_http_port = 38080;
	config->forwarded_rtsp_port = 38554;
	bool registered = false;
	for (const auto& handler : endpoint.server->DeviceService()->Handlers())
		if (handler->name() == "GetNetworkProtocols")
		{
			registered = true;
			BOOST_CHECK(handler->security_level() == osrv::auth::SECURITY_LEVELS::READ_SYSTEM);
		}
	BOOST_REQUIRE(registered);
	for (const auto& [http, https] : {std::pair{true, true}, {false, true}, {true, false}})
	{
		config->http_enabled_ = http;
		config->https_enabled_ = https;
		auto response = endpoint.Call("<d:GetNetworkProtocols/>");
		BOOST_REQUIRE(response->status_code == "200 OK");
		pt::ptree xml;
		pt::read_xml(response->content, xml);
		BOOST_TEST(xml.get<std::string>("s:Envelope.<xmlattr>.xmlns:tds") == osrv::SERVICE_URI::DEVICE);
		BOOST_TEST(xml.get<std::string>("s:Envelope.<xmlattr>.xmlns:tt") == "http://www.onvif.org/ver10/schema");
		const auto& entries = xml.get_child("s:Envelope.s:Body.tds:GetNetworkProtocolsResponse");
		BOOST_REQUIRE_EQUAL(entries.size(), 3u);
		unsigned index = 0;
		const std::vector<std::string> names{"HTTP", "HTTPS", "RTSP"};
		const std::vector<int> ports{18080, 18443, 18554};
		const std::vector<bool> enabled{http, https, true};
		for (const auto& [key, entry] : entries)
		{
			BOOST_TEST(key == "tds:NetworkProtocols");
			BOOST_TEST(entry.get<std::string>("tt:Name") == names[index]);
			BOOST_TEST(entry.get<bool>("tt:Enabled") == enabled[index]);
			BOOST_TEST(entry.get<int>("tt:Port") == ports[index]);
			std::vector<std::string> order;
			for (const auto& field : entry)
				order.push_back(field.first);
			const std::vector<std::string> expected{"tt:Name", "tt:Enabled", "tt:Port"};
			BOOST_TEST(order == expected, boost::test_tools::per_element());
			++index;
		}
	}
	BOOST_TEST(endpoint.Call("<GetNetworkProtocols xmlns='http://www.onvif.org/ver10/device/wsdl'/>")->status_code ==
						 "200 OK");
}

BOOST_AUTO_TEST_CASE(network_protocols_rejects_nonempty_and_wrong_namespace_requests)
{
	DeviceEndpoint endpoint;
	for (const auto& request :
			 {"<d:GetNetworkProtocols><d:Unexpected/></d:GetNetworkProtocols>", "<d:GetNetworkProtocols unexpected='true'/>",
				"<d:GetNetworkProtocols>unexpected</d:GetNetworkProtocols>",
				"<d:GetNetworkProtocols/><d:GetNetworkProtocols/>"})
	{
		auto response = endpoint.Call(request);
		BOOST_TEST(response->status_code == "400 Bad Request");
		pt::ptree xml;
		pt::read_xml(response->content, xml);
		BOOST_TEST(xml.get<std::string>("s:Envelope.s:Body.s:Fault.s:Code.s:Value") == "s:Sender");
		BOOST_TEST(xml.get<std::string>("s:Envelope.s:Body.s:Fault.s:Code.s:Subcode.s:Value") == "ter:InvalidArgVal");
	}
	BOOST_TEST(endpoint.Call("<d:GetNetworkProtocols/>", "urn:wrong")->status_code == "400 Bad Request");
	DeviceEndpoint authenticated({}, osrv::AUTH_SCHEME::WSS);
	auto denied = authenticated.Call("<d:GetNetworkProtocols/>");
	BOOST_TEST(denied->status_code == "400 Bad Request");
	BOOST_TEST(denied->content.string().find("ter:NotAuthorized") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(get_services_http_transport_overrides_advertised_scheme_and_preserves_port_overrides)
{
	DeviceEndpoint endpoint;
	auto config = endpoint.server->GetServerConfigs();
	config->advertised_ipv4_ = "192.0.2.8";
	config->http_port_ = "8080";
	config->https_port_ = "8443";
	config->enabled_http_port_forwarding = true;
	config->forwarded_http_port = 18080;
	for (const auto& scheme : {"auto", "http", "https"})
	{
		config->advertised_web_scheme_ = scheme;
		for (unsigned short advertised : {0, 28080})
		{
			config->advertised_http_port_ = advertised;
			const auto expected = std::string("http://192.0.2.8:") + (advertised ? "28080/" : "18080/");
			for (const auto& include : {"false", "true"})
			{
				auto response = endpoint.Call(std::string("<d:GetServices><d:IncludeCapability>") + include +
																			"</d:IncludeCapability></d:GetServices>");
				BOOST_REQUIRE(response->status_code == "200 OK");
				pt::ptree xml;
				pt::read_xml(response->content, xml);
				const auto& services = xml.get_child("s:Envelope.s:Body.tds:GetServicesResponse");
				BOOST_REQUIRE(!services.empty());
				bool media2 = false;
				for (const auto& [key, service] : services)
				{
					const auto uri = service.get<std::string>("tds:XAddr");
					BOOST_TEST(uri.starts_with(expected));
					if (service.get<std::string>("tds:Namespace") == "http://www.onvif.org/ver20/media/wsdl")
					{
						media2 = true;
						BOOST_TEST(uri == expected + "onvif/media2_service");
					}
				}
				BOOST_TEST(media2);
			}
		}
	}
}
