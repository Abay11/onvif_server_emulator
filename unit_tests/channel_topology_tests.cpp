#include "../utility/ChannelTopology.h"
#include "../rtsp/OsdRenderer.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/PtzInventory.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/test/unit_test.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <filesystem>
#include <fstream>
#include <future>
#include <thread>

using boost::property_tree::ptree;
using utility::media::ChannelTopology;

namespace
{
const char* Bundled = "../../server_configs/channels.config";

struct TemporaryTopology
{
	std::filesystem::path path = std::filesystem::temp_directory_path() /
														("onvif-channels-" + boost::uuids::to_string(boost::uuids::random_generator()()));

	~TemporaryTopology()
	{
		std::error_code ignored;
		std::filesystem::remove(path, ignored);
	}

	void Write(const ptree& document) const
	{
		std::ofstream(path) << utility::media::ChannelConfigJson(document);
	}

	std::string Read() const
	{
		std::ifstream input(path);
		return {std::istreambuf_iterator<char>(input), {}};
	}
};

ptree TopologyWithVideoOnlyChannels(unsigned count)
{
	ptree document;
	boost::property_tree::read_json(Bundled, document);
	auto& channels = document.get_child("channels");
	auto& base = channels.front().second;
	base.put_child("audioOutput", ptree{});
	base.put("audioOutput.mode", "disabled");
	auto& baseMedia = base.get_child("media");
	for (const auto* type : {"AudioOutput", "AudioDecoder"})
	{
		baseMedia.erase(type);
		for (auto& [_, profile] : baseMedia.get_child("MediaProfiles"))
			profile.erase(type);
	}
	while (channels.size() < count)
	{
		const auto suffix = std::to_string(channels.size());
		auto channel = channels.front().second;
		channel.put("token", "Channel" + suffix);
		channel.put("videoSource.token", "VideoSource" + suffix);
		auto& media = channel.get_child("media");
		auto& source = media.get_child("VideoSource").front().second;
		source.put("token", "SourceConfig" + suffix);
		source.put("SourceToken", "VideoSource" + suffix);
		source.put_child("CompatiblePtzNodes", ptree{});
		source.erase("CompatibleAnalyticsConfigurations");

		auto profile = media.get_child("MediaProfiles").front().second;
		profile.put("token", "Profile" + suffix);
		profile.put("VideoSource", "SourceConfig" + suffix);
		profile.put("VideoEncoder", "Encoder" + suffix);
		for (const auto* type : {"AudioSource", "AudioEncoder", "Analytics", "PTZ", "Metadata"})
			profile.erase(type);
		auto& profiles = media.get_child("MediaProfiles");
		profiles.clear();
		profiles.push_back({"", profile});
		for (const auto* catalog : {"VideoEncoder", "VideoEncoderConfigurations"})
		{
			auto& encoders = media.get_child(catalog);
			auto encoder = encoders.front().second;
			encoder.put("token", "Encoder" + suffix);
			encoders.clear();
			encoders.push_back({"", encoder});
		}
		for (const auto* catalog : {"AudioSources", "AudioSource", "AudioEncoder", "PTZ", "PTZConfigurationOptions"})
			media.put_child(catalog, ptree{});
		media.erase("Analytics");
		media.erase("Metadata");
		channels.push_back({"", channel});
	}
	return document;
}

void EnableSpeaker(ptree& channel)
{
	channel.put("audioOutput.mode", "speaker");
	for (const auto* type : {"AudioOutput", "AudioDecoder"})
	{
		ptree catalog;
		catalog.push_back({"", ChannelTopology::DefaultAudioConfiguration(type, channel.get<std::string>("token"))});
		channel.put_child(std::string("media.") + type, std::move(catalog));
	}
}
} // namespace

BOOST_AUTO_TEST_SUITE(ChannelTopologyTests)

BOOST_AUTO_TEST_CASE(BundledChannels)
{
	const auto topology = ChannelTopology::Load(Bundled);
	BOOST_REQUIRE_EQUAL(topology.Channels().size(), 1);
	BOOST_CHECK_EQUAL(topology.Owner("VideoSources", "VideoSource0"), "Channel0");
	BOOST_CHECK_EQUAL(topology.Owner("MediaProfiles", "ProfileToken1"), "Channel0");
	BOOST_CHECK_EQUAL(topology.Owner("AudioOutputs", "AudioOutput_Channel0"), "Channel0");
}

BOOST_AUTO_TEST_CASE(OsdLiveContextsFollowVideoProfileOrderAndPtzAssociation)
{
	using namespace osrv::rtsp;
	auto document = TopologyWithVideoOnlyChannels(2);
	auto& second = document.get_child("channels").back().second;
	auto& first = document.get_child("channels").front().second;
	auto node = first.get_child("media.PTZ").front().second;
	node.put("token", "PtzConfig_2");
	node.put("NodeToken", "PTZNodeToken_2");
	second.get_child("media.PTZ").push_back({"", node});
	ptree compatibility;
	compatibility.push_back({"", ptree("PTZNodeToken_2")});
	auto& secondSource = second.get_child("media.VideoSource").front().second;
	secondSource.put_child("CompatiblePtzNodes", compatibility);
	auto& secondProfile = second.get_child("media.MediaProfiles").front().second;
	secondProfile.put("PTZ", "PtzConfig_2");
	TemporaryTopology path;
	path.Write(document);
	utility::media::MediaProfilesManager manager(Bundled);
	manager.ActivateTopology(path.path.string());
	const auto main = ProfileOsdContext(manager, "ProfileToken0");
	const auto low = ProfileOsdContext(manager, "ProfileToken1");
	const auto alternate = ProfileOsdContext(manager, "Profile1");
	BOOST_CHECK_EQUAL(main.channel, 1);
	BOOST_CHECK_EQUAL(main.stream, 1);
	BOOST_CHECK_EQUAL(low.stream, 2);
	BOOST_CHECK_EQUAL(main.source, low.source);
	BOOST_CHECK_EQUAL(alternate.channel, 2);
	BOOST_CHECK_EQUAL(alternate.stream, 1);
	BOOST_CHECK_NE(main.node, alternate.node);
	BOOST_CHECK(!alternate.node.empty());
	auto aliases = AliasOsdContexts(manager);
	BOOST_CHECK(aliases[0] == main);
	BOOST_CHECK(aliases[1] == low);
	manager.GetProfileByToken("ProfileToken0").put("Name", "Renamed");
	BOOST_CHECK(ProfileOsdContext(manager, "ProfileToken0") == main);
	manager.GetProfileByToken("ProfileToken1").erase("PTZ");
	BOOST_CHECK(ProfileOsdContext(manager, "ProfileToken1").node.empty());
	manager.GetProfileByToken("ProfileToken1").erase("VideoEncoder");
	BOOST_CHECK(AliasOsdContexts(manager)[1] == main);
}

BOOST_AUTO_TEST_CASE(AudioOutputRequiresExplicitModeAndCatalogs)
{
	auto document = TopologyWithVideoOnlyChannels(32);
	auto& channels = document.get_child("channels");
	const ChannelTopology disabled(document);
	BOOST_CHECK(disabled.Media().get_child("AudioOutputs").empty());
	BOOST_CHECK(disabled.Media().get_child("AudioOutput").empty());
	BOOST_CHECK(disabled.Media().get_child("AudioDecoder").empty());
	auto& channel = channels.back().second;
	channel.erase("audioOutput");
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
	channel.put("audioOutput.mode", "speaker");
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);

	channel.put("token", std::string(64, 'X'));
	for (auto& [_, channel] : channels)
		EnableSpeaker(channel);
	const ChannelTopology enabled(document);
	for (const auto* type : {"AudioOutputs", "AudioOutput", "AudioDecoder"})
	{
		const auto& entries = enabled.Media().get_child(type);
		BOOST_CHECK_EQUAL(entries.size(), 32);
		const auto first = entries.front().second.get<std::string>("token");
		const auto last = entries.back().second.get<std::string>("token");
		BOOST_CHECK_EQUAL(enabled.Owner(type, first), "Channel0");
		BOOST_CHECK_EQUAL(enabled.Owner(type, last), std::string(64, 'X'));
		BOOST_CHECK_LE(last.size(), 64);
	}
	channel.put("name", "Renamed output");
	const ChannelTopology renamed(document);
	BOOST_CHECK(renamed.Media().get_child("AudioOutputs") == enabled.Media().get_child("AudioOutputs"));
	channel.put("audioOutput.mode", "file");
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
	channel.put("audioOutput.format", "mp3");
	channel.put("audioOutput.directory", "relative/path");
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
	channel.put("audioOutput.directory", TemporaryTopology{}.path.string());
	BOOST_CHECK_THROW(ChannelTopology{document}.ValidateAudioOutputDirectories(), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(AudioBackchannelPersistsAndRejectsInvalidChanges)
{
	auto document = TopologyWithVideoOnlyChannels(2);
	for (auto& [_, channel] : document.get_child("channels"))
		EnableSpeaker(channel);
	TemporaryTopology file;
	file.Write(document);
	const char* media = "../../server_configs/media_profiles.config";
	utility::media::MediaProfilesManager manager(media);
	manager.ActivateTopology(file.path.string());
	const auto output = manager.SharedConfigs()->get_child("AudioOutput").front().second.get<std::string>("token");
	const auto decoder = manager.SharedConfigs()->get_child("AudioDecoder").front().second.get<std::string>("token");
	const auto other = manager.SharedConfigs()->get_child("AudioDecoder").back().second.get<std::string>("token");
	const std::string profile = "ProfileToken1";
	const auto previous = file.Read();
	BOOST_CHECK_THROW(manager.AddConfigurations(profile, {{"AudioOutput", output}, {"AudioDecoder", other}}),
									osrv::configuration_conflict);
	BOOST_CHECK_EQUAL(file.Read(), previous);
	BOOST_CHECK(!manager.GetProfileByToken(profile).get_child_optional("AudioOutput"));
	manager.AddConfigurations(profile, {{"AudioOutput", output}, {"AudioDecoder", decoder}});
	manager.SetAudioBackchannelConfiguration("AudioOutput", output, "New name", 50);
	const auto saved = file.Read();
	BOOST_CHECK_THROW(manager.SetAudioBackchannelConfiguration("AudioOutput", output, std::string(65, 'x'), 25),
									std::exception);
	BOOST_CHECK_EQUAL(file.Read(), saved);
	BOOST_CHECK_EQUAL(manager.GetConfigByToken(output, "AudioOutput").get<int>("OutputLevel"), 50);

	utility::media::MediaProfilesManager reloaded(media);
	reloaded.ActivateTopology(file.path.string());
	BOOST_CHECK_EQUAL(reloaded.GetProfileByToken(profile).get<std::string>("AudioOutput"), output);
	BOOST_CHECK_EQUAL(reloaded.GetProfileByToken(profile).get<std::string>("AudioDecoder"), decoder);
	BOOST_CHECK_EQUAL(reloaded.GetUseCount(decoder, "AudioDecoder"), 1);
	BOOST_CHECK_EQUAL(reloaded.GetConfigByToken(output, "AudioOutput").get<std::string>("Name"), "New name");
}

BOOST_AUTO_TEST_CASE(OwnershipAndChannelCount)
{
	auto document = TopologyWithVideoOnlyChannels(32);
	auto& channels = document.get_child("channels");
	const ChannelTopology topology(document);
	BOOST_CHECK_EQUAL(topology.Channels().size(), 32);
	BOOST_CHECK_EQUAL(topology.Media().get_child("MediaProfiles").size(), 33);
	BOOST_CHECK_EQUAL(topology.Owner("MediaProfiles", "Profile31"), "Channel31");
	channels.back().second.put("name", "Renamed camera");
	const ChannelTopology renamed(document);
	BOOST_CHECK_EQUAL(renamed.Owner("VideoSources", "VideoSource31"), "Channel31");

	auto& profile = channels.back().second.get_child("media.MediaProfiles").front().second;
	profile.put("AudioSource", "AudioSrcCfg0");
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
	profile.erase("AudioSource");
	profile.put("VideoEncoder", "unknown");
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
	profile.put("VideoEncoder", "Encoder31");
	channels.push_back(channels.back());
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
	channels.clear();
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(ProfileOwnershipPersistsAfterDetach)
{
	namespace fs = std::filesystem;
	struct Fixture
	{
		fs::path path =
				fs::temp_directory_path() / ("onvif-channels-" + boost::uuids::to_string(boost::uuids::random_generator()()));
		Fixture()
		{
			fs::copy_file(Bundled, path);
		}
		~Fixture()
		{
			std::error_code ignored;
			fs::remove(path, ignored);
		}
	} fixture;
	const auto path = fixture.path.string();
	const char* media = "../../server_configs/media_profiles.config";
	utility::media::MediaProfilesManager manager(media);
	manager.ActivateTopology(path);
	const auto token = manager.Create("Pending", {}, false, "profile.pending-1");
	manager.AddConfiguration(token, "VideoEncoder", "VideoEncoderToken1");
	manager.RemoveConfiguration(token, "VideoEncoder");

	utility::media::MediaProfilesManager reloaded(media);
	reloaded.ActivateTopology(path);
	const auto& profile = reloaded.GetProfileByToken(token);
	BOOST_CHECK_EQUAL(profile.get<std::string>("channel"), "Channel0");
	BOOST_CHECK(!profile.get_child_optional("VideoEncoder"));
	BOOST_CHECK(reloaded.Compatible(profile, "VideoEncoder", "VideoEncoderToken0"));
	BOOST_CHECK(!reloaded.Compatible(profile, "VideoEncoder", "unknown"));
}

BOOST_AUTO_TEST_CASE(ProfileCreationCommitsUniqueIdentityInBothLayouts)
{
	using utility::media::MediaProfilesManager;
	for (const bool topology : {false, true})
	{
		TemporaryTopology legacy, channels;
		std::filesystem::copy_file("../../server_configs/media_profiles.config", legacy.path);
		std::filesystem::copy_file(Bundled, channels.path);
		auto open = [&] {
			auto manager = std::make_unique<MediaProfilesManager>(legacy.path.string());
			if (topology)
				manager->ActivateTopology(channels.path.string());
			return manager;
		};
		auto manager = open();
		auto create = [&] {
			try { return manager->Create("Requested", {}, false, "client.profile-42"); }
			catch (const osrv::profile_exists&) { return std::string{}; }
		};
		auto first = std::async(std::launch::async, create);
		auto second = std::async(std::launch::async, create);
		BOOST_CHECK_EQUAL(first.get() + second.get(), "client.profile-42");
		const auto generated = manager->Create("Generated");
		BOOST_CHECK_NE(generated, "client.profile-42");

		const auto& savedFile = topology ? channels : legacy;
		const auto saved = savedFile.Read();
		auto reject = [] { throw std::runtime_error("Simulated persistence failure"); };
		if (topology)
			manager->ReaderWriter()->BeforePublish(reject);
		else
			manager->ReaderWriter()->BeforeSave([&](const std::string&) { reject(); });
		BOOST_CHECK_THROW(manager->Create("Rejected", {}, false, "rejected"), std::runtime_error);
		BOOST_CHECK_THROW(manager->GetProfileByToken("rejected"), osrv::no_such_profile);
		BOOST_CHECK_EQUAL(savedFile.Read(), saved);

		manager = open();
		BOOST_CHECK_EQUAL(manager->GetProfileByToken("client.profile-42").get<std::string>("Name"), "Requested");
		BOOST_CHECK_EQUAL(manager->GetProfileByToken(generated).get<std::string>("Name"), "Generated");
		manager->AddConfiguration("client.profile-42", "VideoSource", "VideoSrcConfigToken0");
		manager = open();
		const auto& profile = manager->GetProfileByToken("client.profile-42");
		BOOST_CHECK_EQUAL(profile.get<std::string>("VideoSource"), "VideoSrcConfigToken0");
		BOOST_CHECK_EQUAL(profile.get<std::string>("channel", ""), topology ? "Channel0" : "");
	}
}

BOOST_AUTO_TEST_CASE(ProfileCapacityClampsAtStartupAndSerializesLastSlot)
{
	using utility::media::MediaProfilesManager;
	TemporaryTopology channels;
	std::filesystem::copy_file(Bundled, channels.path);
	MediaProfilesManager manager("../../server_configs/media_profiles.config");
	manager.ActivateTopology(channels.path.string());
	manager.InitializeProfileCapacity(1);
	BOOST_CHECK_EQUAL(manager.ProfileCapacity(), 2);
	BOOST_CHECK_THROW(manager.Create("At capacity"), osrv::profile_capacity_reached);

	manager.InitializeProfileCapacity(3);
	auto create = [&] {
		try { return manager.Create("Last slot"); }
		catch (const osrv::profile_capacity_reached&) { return std::string{}; }
	};
	auto first = std::async(std::launch::async, create);
	auto second = std::async(std::launch::async, create);
	const auto firstToken = first.get();
	const auto secondToken = second.get();
	BOOST_REQUIRE_NE(firstToken.empty(), secondToken.empty());
	manager.Delete(firstToken + secondToken);
	BOOST_CHECK_EQUAL(manager.ProfileCapacity(), 3);
	BOOST_CHECK(!manager.Create("Freed slot").empty());
}


BOOST_AUTO_TEST_CASE(ForwardAudioModesAndLegacyCatalog)
{
	using namespace utility::media;
	for (const auto& format : StandardForwardAudioFormats)
	{
		ptree encoder;
		encoder.put("Encoding", std::string(format.media2Encoding));
		encoder.put("WireVariant", std::string(format.variant));
		encoder.put("Bitrate", format.bitrate);
		encoder.put("SampleRate", format.sampleRate);
		BOOST_CHECK_EQUAL(ResolveAudioFormat(encoder).rtpEncoding, format.rtpEncoding);
		encoder.put("Name", "Duplicate display name");
		BOOST_CHECK_EQUAL(ResolveAudioFormat(encoder).rtpEncoding, format.rtpEncoding);
		encoder.put("SampleRate", 16);
		BOOST_CHECK_THROW(ResolveAudioFormat(encoder), std::invalid_argument);
	}
	auto document = TopologyWithVideoOnlyChannels(2);
	auto& catalog = document.get_child("channels").front().second.get_child("media.AudioEncoder");
	catalog.erase(std::next(catalog.begin()), catalog.end());
	auto& old = catalog.front().second;
	old.erase("WireVariant");
	old.put("Encoding", "G711");
	const ChannelTopology before(document);
	BOOST_CHECK_EQUAL(ResolveAudioFormat(before.Media().get_child("AudioEncoder").front().second).variant, "PCMU");

	old.put("Encoding", "G726");
	old.put("Bitrate", 24);
	const ChannelTopology after(document);
	const auto& encoders = after.Media().get_child("AudioEncoder");
	BOOST_REQUIRE_EQUAL(encoders.size(), 4);
	BOOST_CHECK_EQUAL(ResolveAudioFormat(encoders.front().second).variant, "G726");
	BOOST_CHECK_EQUAL(after.Owner("AudioEncoder", "AudioEnc_G726-AAL2_Channel0"), "Channel0");
	BOOST_CHECK_EQUAL(after.Media().get_child("AudioEncoder").front().second.get<std::string>("token"), "AudioEncCfg0");
	BOOST_CHECK(after.Media() == ChannelTopology(document).Media());
	old.put("Bitrate", 48);
	BOOST_CHECK_THROW(ChannelTopology{document}, std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(Rfc3551CodewordsCrossOctets)
{
	const std::vector<std::vector<unsigned char>> msb{
		{0xc6, 0xc6}, {0x62, 0xaf, 0x0e}, {0x38, 0xd2, 0x7c, 0x16}, {0x1a, 0x1b, 0x2b, 0xf0, 0x26}};
	const std::vector<std::vector<unsigned char>> lsb{
		{0x93, 0x93}, {0x43, 0x75, 0xc6}, {0x83, 0x2d, 0xc7, 0x61}, {0x03, 0x35, 0x79, 0x79, 0x30}};
	for (unsigned bits = 2; bits <= 5; ++bits)
	{
		auto encoded = msb[bits - 2];
		BOOST_REQUIRE(utility::media::PackG726Rfc3551(encoded.data(), encoded.size(), bits));
		BOOST_CHECK_EQUAL_COLLECTIONS(encoded.begin(), encoded.end(), lsb[bits - 2].begin(), lsb[bits - 2].end());
	}
	auto truncated = msb[1];
	BOOST_CHECK(!utility::media::PackG726Rfc3551(truncated.data(), 2, 3));
}

BOOST_AUTO_TEST_CASE(ForwardAudioOwnershipAndAtomicPersistence)
{
	using namespace utility::media;
	auto document = TopologyWithVideoOnlyChannels(2);
	auto& channel = document.get_child("channels").front().second;
	auto& catalog = channel.get_child("media");
	auto input = catalog.get_child("AudioSources").front().second;
	input.put("Token", "SecondInput");
	catalog.get_child("AudioSources").push_back({"", input});
	auto source = catalog.get_child("AudioSource").front().second;
	source.put("token", "SecondSourceConfig");
	source.put("SourceToken", "SecondInput");
	catalog.get_child("AudioSource").push_back({"", source});
	const std::string first = "ProfileToken0", second = "AudioOnly";
	const std::string shared = "AudioEncCfg0", aal2 = "AudioEnc_G726-AAL2_Channel0";
	auto profile = catalog.get_child("MediaProfiles").front().second;
	profile.put("token", second);
	profile.put("AudioSource", "SecondSourceConfig");
	for (const auto* type : {"VideoSource", "VideoEncoder", "Analytics", "PTZ", "Metadata"})
		profile.erase(type);
	catalog.get_child("MediaProfiles").push_back({"", profile});
	TemporaryTopology file;
	file.Write(document);
	const char* media = "../../server_configs/media_profiles.config";
	MediaProfilesManager manager(media);
	manager.ActivateTopology(file.path.string());
	BOOST_CHECK_NE(manager.EffectiveAudio(manager.GetProfileByToken(first))->source,
			manager.EffectiveAudio(manager.GetProfileByToken(second))->source);
	BOOST_CHECK_EQUAL(manager.ReferencingProfiles("AudioEncoder", shared).size(), 2);
	auto incomplete = profile;
	incomplete.erase("AudioEncoder");
	BOOST_CHECK_THROW(manager.EffectiveAudio(incomplete), osrv::incomplete_configuration);
	BOOST_CHECK(!manager.EffectiveAudio(manager.GetProfileByToken("Profile1")));
	BOOST_CHECK_THROW(manager.AddConfiguration("Profile1", "AudioEncoder", shared), osrv::configuration_conflict);
	BOOST_CHECK_THROW(manager.SetForwardAudio("AudioSource", "SecondSourceConfig", {}, "UnknownInput", {}), std::invalid_argument);

	// An unrelated saved profile edit must survive the live attachment save.
	auto& pending = catalog.get_child("MediaProfiles").back().second;
	pending.put("Name", "Pending topology edit");
	file.Write(document);
	manager.SetForwardAudio("AudioEncoder", aal2, "Same display name", {}, 24, second);
	BOOST_CHECK_EQUAL(manager.EffectiveAudio(manager.GetProfileByToken(second))->format->rtpEncoding, "AAL2-G726-24");
	BOOST_CHECK_EQUAL(manager.GetUseCount(shared, "AudioEncoder"), 1);
	BOOST_CHECK_EQUAL(manager.GetUseCount(aal2, "AudioEncoder"), 1);

	// Concurrent field edits serialize through a single catalog revision.
	std::exception_ptr nameFailure, bitrateFailure;
	std::thread rename([&] {
		try { manager.SetForwardAudio("AudioEncoder", aal2, "Renamed", {}, {}); }
		catch (...) { nameFailure = std::current_exception(); }
	});
	std::thread rate([&] {
		try { manager.SetForwardAudio("AudioEncoder", aal2, {}, {}, 40); }
		catch (...) { bitrateFailure = std::current_exception(); }
	});
	rename.join();
	rate.join();
	BOOST_REQUIRE(!nameFailure);
	BOOST_REQUIRE(!bitrateFailure);
	const auto saved = file.Read();
	manager.ReaderWriter()->BeforePublish([] { throw std::runtime_error("Simulated RTSP preflight failure"); });
	BOOST_CHECK_THROW(manager.SetForwardAudio("AudioEncoder", aal2, {}, {}, 16), std::runtime_error);
	BOOST_CHECK_EQUAL(file.Read(), saved);
	BOOST_CHECK_EQUAL(manager.GetConfigByToken(aal2, "AudioEncoder").get<int>("Bitrate"), 40);
	manager.ReaderWriter()->BeforePublish({});

	MediaProfilesManager reloaded(media);
	reloaded.ActivateTopology(file.path.string());
	BOOST_CHECK_EQUAL(reloaded.GetProfileByToken(second).get<std::string>("Name"), "Pending topology edit");
	BOOST_CHECK_EQUAL(reloaded.GetProfileByToken(second).get<std::string>("AudioEncoder"), aal2);
	BOOST_CHECK_EQUAL(reloaded.GetConfigByToken(aal2, "AudioEncoder").get<std::string>("Name"), "Renamed");
	BOOST_CHECK_EQUAL(reloaded.EffectiveAudio(reloaded.GetProfileByToken(second))->format->bitrate, 40);

	// Removing an explicit token from a pending topology is a conflict even
	// when startup would derive a default variant with the same spelling.
	boost::property_tree::read_json(file.path.string(), document);
	auto& changed = document.get_child("channels").front().second.get_child("media");
	auto& encoders = changed.get_child("AudioEncoder");
	for (auto it = encoders.begin(); it != encoders.end(); ++it)
		if (it->second.get<std::string>("token") == aal2)
		{
			encoders.erase(it);
			break;
		}
	changed.get_child("MediaProfiles").back().second.put("AudioEncoder", shared);
	file.Write(document);
	BOOST_CHECK_THROW(manager.SetForwardAudio("AudioEncoder", aal2, {}, {}, 16), osrv::configuration_conflict);
	BOOST_CHECK_EQUAL(manager.GetConfigByToken(aal2, "AudioEncoder").get<int>("Bitrate"), 40);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_CASE(PtzRoutesFollowLiveCatalogAndNodeOwnership)
{
	using namespace osrv::ptz;
	const auto* legacy = "../../server_configs/media_profiles.config";
	utility::media::MediaProfilesManager manager(legacy);
	Tree settings;
	boost::property_tree::read_json("../../server_configs/ptz.config", settings);
	auto nodes = settings.get_child("Nodes");
	const auto lock = manager.Lock();
	NormalizeNodes(nodes, manager.ReaderWriter()->ConfigsTree(), false);
	const auto resolve = [&](const char* profile) { return ResolveProfile(manager, nodes, manager.GetProfileByToken(profile)); };
	const auto legacyRoute = resolve("ProfileToken0");
	BOOST_REQUIRE(legacyRoute);
	BOOST_CHECK_EQUAL(legacyRoute->channel, "VideoSource0");
	BOOST_CHECK_EQUAL(legacyRoute->route.source, "VideoSource0");

	auto topology = TopologyWithVideoOnlyChannels(2);
	auto& second = topology.get_child("channels").back().second.get_child("media");
	const auto& first = topology.get_child("channels").front().second.get_child("media");
	second.put_child("PTZ", first.get_child("PTZ"));
	second.put_child("PTZConfigurationOptions", first.get_child("PTZConfigurationOptions"));
	auto& config = second.get_child("PTZ").front().second;
	config.put("token", "SecondPtzConfig");
	config.put("NodeToken", "SecondPtzNode");
	second.get_child("PTZConfigurationOptions").front().second.put("token", "SecondPtzConfig");
	auto& video = second.get_child("VideoSource").front().second;
	video.get_child("CompatiblePtzNodes").push_back({"", Tree("SecondPtzNode")});
	second.get_child("MediaProfiles").front().second.put("PTZ", "SecondPtzConfig");
	TemporaryTopology file;
	file.Write(topology);
	manager.ActivateTopology(file.path.string());
	nodes = settings.get_child("Nodes");
	NormalizeNodes(nodes, manager.ReaderWriter()->ConfigsTree(), true);
	const auto main = resolve("ProfileToken0"), sub = resolve("ProfileToken1"), other = resolve("Profile1");
	BOOST_REQUIRE(main && sub && other);
	BOOST_CHECK_EQUAL(main->route.node, sub->route.node);
	BOOST_CHECK_EQUAL(main->channel, "Channel0");
	BOOST_CHECK_EQUAL(other->route.node, "SecondPtzNode");
	BOOST_CHECK_EQUAL(other->channel, "Channel1");
	auto detached = manager.GetProfileByToken("Profile1");
	detached.erase("PTZ");
	BOOST_CHECK(!ResolveProfile(manager, nodes, detached));
	detached.put("PTZ", main->route.configuration);
	BOOST_CHECK(!ResolveProfile(manager, nodes, detached));
}
