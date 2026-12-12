#include "../onvif/Notification.h"
#include "../onvif/SceneDescription.h"
#include "../onvif_services/analytics_service.h"
#include "../utility/AnalyticsReader.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/ConfigValidation.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/MetadataConfiguration.h"
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/test/unit_test.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <filesystem>
#include <fstream>

namespace
{
using boost::property_tree::ptree;
using osrv::scene::Buffer;
namespace analytics = osrv::analytics;
namespace scene = osrv::scene;
constexpr const char* TrackerToken = "AnalyticsConfig_0";

std::string moduleRequest(const std::string& operation, const std::string& body,
													const std::string& token = TrackerToken)
{
	return "<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
				 "xmlns:tan='http://www.onvif.org/ver20/analytics/wsdl' xmlns:tt='http://www.onvif.org/ver10/schema'>"
				 "<s:Body><tan:" +
				 operation + "><tan:ConfigurationToken>" + token + "</tan:ConfigurationToken>" + body + "</tan:" + operation +
				 "></s:Body></s:Envelope>";
}

std::string trackerEntry(const std::string& items, const std::string& name = scene::ModuleName,
												 const std::string& type = "module:ObjectTracker",
												 std::string_view uri = scene::ModuleNamespace)
{
	return "<tan:AnalyticsModule xmlns:module='" + std::string(uri) + "' Name='" + name + "' Type='" + type +
				 "'><tt:Parameters>" + items + "</tt:Parameters></tan:AnalyticsModule>";
}

std::string parameter(std::string_view name, std::string_view value)
{
	return "<tt:SimpleItem Name='" + std::string(name) + "' Value='" + std::string(value) + "'/>";
}

struct ModuleFixture
{
	std::filesystem::path directory = std::filesystem::temp_directory_path() /
																		("onvif-modules-" + boost::uuids::to_string(boost::uuids::random_generator()()));
	std::filesystem::path legacy = directory / "media_profiles.config";
	std::filesystem::path channels = directory / "channels.config";

	ModuleFixture()
	{
		std::filesystem::create_directory(directory);
		std::filesystem::copy_file("../../server_configs/media_profiles.config", legacy);
		std::filesystem::copy_file("../../server_configs/channels.config", channels);
	}
	~ModuleFixture()
	{
		std::error_code ignored;
		std::filesystem::remove_all(directory, ignored);
	}
};
} // namespace
BOOST_AUTO_TEST_SUITE(SceneDescription)
BOOST_AUTO_TEST_CASE(module_inventory_and_media_configuration_share_parameters)
{
	ptree profiles;
	boost::property_tree::read_json("../../server_configs/media_profiles.config", profiles);
	auto tracker = profiles.get_child("Analytics").front().second;
	tracker.put_child("supportedSceneModules", {}).push_back({"", ptree(scene::ModuleName)});
	tracker.get_child("supportedSceneModules").push_back({"", ptree(scene::FaceModule)});
	tracker.put_child("sceneModules", {}).push_back({"", ptree(scene::ModuleName)});
	ptree legacy;
	legacy.put("Name", "Legacy");
	legacy.put("Type", "tt:MotionRegionDetector");
	legacy.put("Parameters.Sensitivity", "5");
	tracker.put_child("analyticsModules", {}).push_back({"", legacy});

	const auto supported = analytics::supportedModules(tracker);
	BOOST_REQUIRE(supported.size() == 2u);
	const auto& description = supported.front().second;
	BOOST_TEST(description.get<std::string>("<xmlattr>.Name") == scene::ModuleType);
	BOOST_TEST(description.get<std::string>("<xmlattr>.xmlns:osrv") == scene::ModuleNamespace);
	BOOST_TEST(description.get<bool>("<xmlattr>.fixed"));
	BOOST_TEST(description.get<int>("<xmlattr>.maxInstances") == 1);
	BOOST_TEST(description.get_child("tt:Parameters").size() == 2u);

	ptree installed, media;
	analytics::fillInstalledModules(tracker, installed, "tt:AnalyticsModule");
	analytics::fillConfiguration(tracker, media, profiles);
	BOOST_TEST((installed == media.get_child("tt:AnalyticsEngineConfiguration")));
	BOOST_REQUIRE(installed.size() == 2u);
	BOOST_TEST(installed.front().second.get<std::string>("tt:Parameters.tt:SimpleItem.<xmlattr>.Value") == "5");
	const auto& module = installed.back().second;
	BOOST_TEST(module.get<std::string>("<xmlattr>.Name") == scene::ModuleName);
	BOOST_TEST(module.get<std::string>("<xmlattr>.Type") == scene::ModuleType);
	const auto& parameters = module.get_child("tt:Parameters");
	BOOST_REQUIRE(parameters.size() == 2u);
	BOOST_TEST(parameters.front().second.get<std::string>("<xmlattr>.Value") == "1");
	BOOST_TEST(parameters.back().second.get<std::string>("<xmlattr>.Value") == "true");

	tracker.put("token", "different-token");
	tracker.put_child("sceneModules", {});
	installed.clear();
	analytics::fillInstalledModules(tracker, installed, "tt:AnalyticsModule");
	BOOST_TEST(installed.size() == 1u);
	BOOST_TEST((analytics::supportedModules(tracker) == supported));
}

BOOST_AUTO_TEST_CASE(module_updates_are_atomic_and_persist_in_both_catalogs)
{
	using utility::media::MediaProfilesManager;
	for (const bool native : {false, true})
	{
		BOOST_TEST_CONTEXT("Native channel catalog = " << native)
		{
			ModuleFixture fixture;
			auto open = [&] {
				auto manager = std::make_unique<MediaProfilesManager>(fixture.legacy.string());
				if (native)
					manager->ActivateTopology(fixture.channels.string());
				manager->ReaderWriter()->BeforeSave(
						[](const std::string& json) { utility::ValidateConfig("media_profiles.config", json); });
				return manager;
			};
			auto manager = open();
			auto& initial =
					utility::AnalyticsConfigurationReaderByToken(TrackerToken, manager->ReaderWriter()->ConfigsTree()).Config();
			initial.put_child(scene::TrackerSettingsKey, {});
			manager->ReaderWriter()->Save();
			manager = open();
			BOOST_TEST(manager->GetConfigByToken(TrackerToken, "Analytics").get_child(scene::TrackerSettingsKey).empty());
			manager->ReaderWriter()->OnSave([] { throw std::runtime_error("Module edits must leave RTSP routes intact"); });
			utility::AnalyticsRules rules(manager->ReaderWriter()->ConfigsTree(), [](const auto&, const auto&) {});
			auto modify = [&](const std::string& entries) {
				return analytics::executeModuleRequest("ModifyAnalyticsModules",
																							 moduleRequest("ModifyAnalyticsModules", entries), *manager, rules);
			};
			auto reject = [&](const std::string& entries, const std::string& fault) {
				BOOST_CHECK_EXCEPTION(modify(entries), std::runtime_error,
															[&](const std::runtime_error& error) { return error.what() == fault; });
			};
			const auto likelihood = trackerEntry(parameter(scene::ClassificationLikelihood, " +4e-1 "));
			const auto descriptor = trackerEntry(parameter(scene::IncludeBodyDescriptor, "0"));
			BOOST_TEST(modify(likelihood).empty());
			auto tracker = [&]() -> const ptree& {
				return manager->GetConfigByToken(TrackerToken, "Analytics").get_child(scene::TrackerSettingsKey);
			};
			BOOST_TEST(tracker().get<float>(scene::ClassificationLikelihood) == 0.4f);
			BOOST_TEST(!tracker().get_optional<bool>(scene::IncludeBodyDescriptor));
			BOOST_TEST(modify(descriptor).empty());
			const auto committed = tracker();
			const auto runtime = rules.Snapshot();
			const auto& file = native ? fixture.channels : fixture.legacy;
			auto read = [&] {
				std::ifstream stream(file);
				return std::string(std::istreambuf_iterator<char>(stream), {});
			};
			const auto saved = read();
			for (const auto* invalid : {"NaN", "INF", "-0.1", "1.01", "0x1", "+-0", "0.5x", ""})
				reject(trackerEntry(parameter(scene::ClassificationLikelihood, invalid)), "InvalidModule");
			reject(trackerEntry(parameter(scene::IncludeBodyDescriptor, "False")), "InvalidModule");
			reject(trackerEntry(parameter("UnknownParameter", "1")), "InvalidModule");
			reject(trackerEntry(parameter(scene::IncludeBodyDescriptor, "true") +
													parameter(scene::IncludeBodyDescriptor, "false")),
						 "InvalidModule");
			reject(trackerEntry("", scene::ModuleName, "undeclared:ObjectTracker"), "InvalidModule");
			reject(trackerEntry("", scene::ModuleName, "module:ObjectTracker", "urn:other"), "TypeChangeProhibited");
			reject(trackerEntry("", scene::ModuleName, "module:FaceRecognition"), "TypeChangeProhibited");
			reject(trackerEntry("", "unknown"), "NameNotExistent");
			reject(trackerEntry(parameter(scene::IncludeBodyDescriptor, "true")) + trackerEntry("", "unknown"),
						 "NameNotExistent");
			reject(likelihood + descriptor, "InvalidModule");
			auto fail = [] { throw std::runtime_error("Simulated save failure"); };
			if (native)
				manager->ReaderWriter()->BeforePublish(fail);
			else
				manager->ReaderWriter()->BeforeSave([&](const std::string&) { fail(); });
			reject(trackerEntry(parameter(scene::IncludeBodyDescriptor, "true")), "ConfigurationConflict");
			BOOST_TEST((tracker() == committed));
			BOOST_TEST((rules.Snapshot() == runtime));
			BOOST_TEST(read() == saved);
			manager = open();
			BOOST_TEST((tracker() == committed));
			utility::AnalyticsRules reloaded(manager->ReaderWriter()->ConfigsTree(), [](const auto&, const auto&) {});
			BOOST_TEST((reloaded.Snapshot() == runtime));
		}
	}
}
BOOST_AUTO_TEST_CASE(supported_sample_contains_license_plate_descriptor)
{
	auto xml = osrv::scene::FrameXml(osrv::scene::SampleFrame());
	bool found = false;
	for (const auto& [name, node] : xml)
		if (name == "tt:Object")
			if (auto plate = node.get_child_optional("tt:Appearance.tt:LicensePlateInfo"))
			{
				found = true;
				BOOST_TEST(plate->get<std::string>("tt:PlateNumber") == "TEST123");
				BOOST_TEST(plate->get<std::string>("tt:CountryCode") == "US");
				BOOST_TEST(plate->get<double>("tt:PlateNumber.<xmlattr>.Likelihood") == 0.95);
			}
	BOOST_TEST(found);
}
BOOST_AUTO_TEST_CASE(snapshots_are_immutable_scoped_and_independent)
{
	Buffer buffer;
	BOOST_TEST(buffer.Sample("source", {{"analytics", {}}}, "7", -0.25, 0, "2000-01-01T00:00:00Z", "Human") == "7");
	auto first = buffer.Read("source", "analytics", 0).frames.front();
	BOOST_TEST(buffer.Read("source", "analytics", 0).frames.front().get() == first.get());
	buffer.Sample("source", {{"analytics", {}}}, "7", 0.25, 0, "2000-01-01T00:00:02Z", "Human");
	auto next = buffer.Read("source", "analytics", first->sequence);
	BOOST_REQUIRE(next.frames.size() == 1);
	BOOST_TEST(first->objects.front().x == -0.25);
	BOOST_TEST(next.frames.front()->objects.front().x == 0.25);
	BOOST_TEST(buffer.Read("other", "analytics", 0).frames.empty());
	BOOST_TEST(buffer.Read("source", "other", 0).frames.empty());
}
BOOST_AUTO_TEST_CASE(human_descriptors_are_optional_and_follow_observations)
{
	Buffer buffer;
	auto face = osrv::scene::SampleHumanFace();
	face.yaw = -30;
	face.pitch = 15;
	face.roll = 5;
	face.opticals = true;
	buffer.Sample("source", {{"analytics", {}}}, "face", 0, 0, "2000-01-01T00:00:00Z", "HumanFace", {}, {},
								osrv::scene::FaceModule, {}, {}, face);
	auto first = buffer.Read("source", "analytics", 0).frames.front();
	auto appearance = osrv::scene::FrameXml(*first).get_child("tt:Object.tt:Appearance");
	BOOST_TEST(appearance.get<double>("tt:HumanFace.fc:PoseAngle.fc:PoseAngles.<xmlattr>.yaw") == -30);
	BOOST_TEST(appearance.get<double>("tt:HumanFace.fc:PoseAngle.fc:PoseAngles.<xmlattr>.pitch") == 15);
	BOOST_TEST(appearance.get<double>("tt:HumanFace.fc:PoseAngle.fc:PoseAngles.<xmlattr>.roll") == 5);
	BOOST_TEST(appearance.get<bool>("tt:HumanFace.fc:Accessory.fc:Opticals.fc:Wear"));
	BOOST_TEST(!appearance.get<bool>("tt:HumanFace.fc:Accessory.fc:Mask.fc:Wear"));
	BOOST_TEST(!appearance.get_child_optional("tt:HumanBody"));
	// A class label alone does not fabricate a descriptor; a new observation can omit it.
	buffer.Sample("source", {{"analytics", {}}}, "face", 0, 0, "2000-01-01T00:00:01Z", "HumanFace", {}, {},
								osrv::scene::FaceModule);
	auto latest = buffer.Read("source", "analytics", first->sequence).frames.front();
	BOOST_TEST(!osrv::scene::FrameXml(*latest).get_child_optional("tt:Object.tt:Appearance.tt:HumanFace"));
	BOOST_REQUIRE(first->objects.front().face);
	BOOST_TEST(first->objects.front().face->yaw == -30);
}
BOOST_AUTO_TEST_CASE(supported_scene_descriptors_match_the_synthetic_samples)
{
	ptree profiles;
	boost::property_tree::read_json("../../server_configs/media_profiles.config", profiles);
	utility::AnalyticsRules rules(profiles, [](const auto&, const auto&) {});
	auto tracker = osrv::scene::FrameXml(rules.SupportedScene(osrv::scene::ModuleName));
	const auto& body = tracker.get_child("tt:Object.tt:Appearance.tt:HumanBody");
	BOOST_TEST(body.get<std::string>("<xmlattr>.xmlns:bd") == "http://www.onvif.org/ver20/analytics/humanbody");
	BOOST_TEST(body.get<int>("bd:BodyMetric.bd:Height") == 175);
	BOOST_TEST(body.get<std::string>("bd:Clothing.bd:Tops.bd:Category") == "LongSleeve");
	BOOST_TEST(body.get<std::string>("bd:Clothing.bd:Bottoms.bd:Style") == "Jeans");
	BOOST_TEST(body.get<int>("bd:Clothing.bd:Tops.bd:Color.tt:ColorCluster.tt:Color.<xmlattr>.Y") == 100);
	BOOST_TEST(body.get<std::string>("bd:Behaviour.bd:Activity") == "Walking");
	auto face = osrv::scene::FrameXml(rules.SupportedScene(osrv::scene::FaceModule));
	BOOST_TEST(face.get<std::string>("tt:Object.tt:Appearance.tt:HumanFace.<xmlattr>.xmlns:fc") ==
						 "http://www.onvif.org/ver20/analytics/humanface");
	BOOST_TEST(face.get<double>("tt:Object.tt:Appearance.tt:HumanFace.fc:PoseAngle.fc:PoseAngles.<xmlattr>.yaw") == 0);
}
BOOST_AUTO_TEST_CASE(deletion_does_not_recycle_object_ids)
{
	Buffer buffer;
	auto id = buffer.Sample("source", {{"analytics", {}}}, "7", 0, 0, "2000-01-01T00:00:00Z");
	buffer.Forget("source", {{"analytics", {}}}, "7", "2000-01-01T00:00:01Z");
	auto deleted = buffer.Read("source", "analytics", 0).frames.front();
	BOOST_TEST(deleted->objects.empty());
	BOOST_REQUIRE(deleted->deleted.size() == 1);
	BOOST_TEST(deleted->deleted.front() == id);
	BOOST_TEST(buffer.Sample("source", {{"analytics", {}}}, "7", 0, 0, "2000-01-01T00:00:02Z") != id);
}
BOOST_AUTO_TEST_CASE(slow_readers_recover_current_state_without_blocking_fast_readers)
{
	Buffer buffer;
	buffer.Sample("source", {{"analytics", {}}}, "1", 0, 0, "2000-01-01T00:00:00Z");
	auto slow = buffer.Read("source", "analytics", 0).frames.front()->sequence;
	const auto plate = buffer.Sample("source", {{"analytics", {}}}, "2", 0, 0, "2000-01-01T00:00:00Z",
																	"LicensePlate", {}, {}, scene::LprModule);
	const auto face = buffer.Sample("source", {{"analytics", {}}}, "3", 0, 0, "2000-01-01T00:00:00Z",
																 "HumanFace", {}, {}, scene::FaceModule);
	auto cursor = buffer.Read("source", "analytics", 0).frames.back()->sequence;
	for (unsigned i = 0; i < 200; ++i)
	{
		buffer.Sample("source", {{"analytics", {}}}, "1", double(i % 10) / 10, 0, "2000-01-01T00:00:01Z");
		auto batch = buffer.Read("source", "analytics", cursor);
		BOOST_REQUIRE(batch.frames.size() == 1);
		BOOST_TEST(!batch.skipped);
		cursor = batch.frames.front()->sequence;
	}
	auto recovered = buffer.Read("source", "analytics", slow);
	BOOST_TEST(recovered.skipped);
	BOOST_REQUIRE_EQUAL(recovered.frames.size(), 3u);
	BOOST_TEST(recovered.frames[0]->module == scene::LprModule);
	BOOST_TEST(recovered.frames[0]->objects.front().id == plate);
	BOOST_TEST(recovered.frames[1]->module == scene::FaceModule);
	BOOST_TEST(recovered.frames[1]->objects.front().id == face);
	BOOST_TEST(recovered.frames[2]->module == scene::ModuleName);
	BOOST_TEST(recovered.frames[2]->sequence == cursor);
	// A quiet source's last snapshot survives a burst from other configurations.
	for (unsigned i = 0; i < 150; ++i)
		buffer.Sample("busy", {{"other", {}}}, "1", 0, 0, "2000-01-01T00:00:02Z");
	BOOST_REQUIRE(buffer.Read("source", "analytics", 0).frames.size() == 3);
	for (unsigned i = 2; i < 70; ++i)
		buffer.Sample("source", {{"analytics", {}}}, std::to_string(i), 0, 0, "2000-01-01T00:00:03Z");
	BOOST_TEST(buffer.Read("source", "analytics", 0).frames.back()->objects.size() == 64);
}
BOOST_AUTO_TEST_CASE(scene_frames_and_rule_events_use_the_same_sample_identity_and_time)
{
	ptree profiles;
	boost::property_tree::read_json("../../server_configs/media_profiles.config", profiles);
	auto& analytics = profiles.get_child("Analytics");
	auto sibling = analytics.front().second;
	sibling.put("token", "SiblingTracker");
	analytics.push_back({"", sibling});
	profiles.get_child("VideoSource")
			.front()
			.second.get_child("CompatibleAnalyticsConfigurations")
			.push_back({"", ptree("SiblingTracker")});
	using namespace std::chrono_literals;
	utility::counting::Time now = std::chrono::sys_days(std::chrono::year(2026) / 1 / 1) + 1s;
	utility::AnalyticsRules rules(profiles, [](const auto&, const auto&) {}, [&] { return now; });
	rules.Execute(
			"CreateRules",
			"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
			"xmlns:tan='http://www.onvif.org/ver20/analytics/wsdl' "
			"xmlns:tt='http://www.onvif.org/ver10/"
			"schema'><s:Body><tan:CreateRules><tan:ConfigurationToken>AnalyticsConfig_0</tan:ConfigurationToken><tan:Rule "
			"Name='scene-line' Type='tt:LineDetector'><tt:Parameters/></tan:Rule></tan:CreateRules></s:Body></s:Envelope>");
	rules.SampleObject("VideoSource0", "7", -0.25, 0, "Human");
	auto before = rules.Scenes()->Read("VideoSource0", "AnalyticsConfig_0", 0).frames.front();
	ptree settings;
	settings.put(scene::ClassificationLikelihood, 0.25f);
	settings.put(scene::IncludeBodyDescriptor, false);
	rules.CommitTrackerSettings(TrackerToken, settings, [] {});
	now += 200ms;
	rules.ObserveTrackedObject("VideoSource0", "7", 0.125, 0, "Human");
	auto observation = rules.Scenes()->Read("VideoSource0", TrackerToken, before->sequence).frames.front();
	BOOST_TEST(observation->utc_time == "2026-01-01T00:00:01.200000Z");
	BOOST_TEST(observation->objects.front().id == before->objects.front().id);
	BOOST_TEST(observation->objects.front().classification_likelihood == 0.25f);
	BOOST_TEST(!observation->objects.front().body);
	auto shape = scene::FrameXml(*observation).get_child("tt:Object.tt:Appearance.tt:Shape");
	BOOST_TEST(shape.get<double>("tt:BoundingBox.<xmlattr>.left") == 0.045, boost::test_tools::tolerance(1e-9));
	BOOST_TEST(shape.get<double>("tt:BoundingBox.<xmlattr>.right") == 0.205, boost::test_tools::tolerance(1e-9));
	BOOST_TEST(shape.get<double>("tt:CenterOfGravity.<xmlattr>.x") == 0.125);
	auto siblingObservation = rules.Scenes()->Read("VideoSource0", "SiblingTracker", 0).frames.front();
	BOOST_TEST(siblingObservation->utc_time == observation->utc_time);
	BOOST_TEST(siblingObservation->objects.front().classification_likelihood == 1.0f);
	BOOST_TEST(siblingObservation->objects.front().body.has_value());
	BOOST_TEST(rules.Scenes()->Read("OtherSource", TrackerToken, 0).frames.empty());
	now += 200ms;
	auto events = rules.SampleObject("VideoSource0", "7", 0.25, 0, "Human");
	BOOST_REQUIRE(events.size() == 1);
	auto frame = rules.Scenes()->Read("VideoSource0", TrackerToken, observation->sequence).frames.front();
	BOOST_TEST(events.front().data_value == frame->objects.front().id);
	BOOST_TEST(events.front().utc_time == frame->utc_time);
	BOOST_TEST(frame->objects.front().classification == "Human");
	BOOST_TEST(frame->objects.front().id == before->objects.front().id);
	BOOST_TEST(!frame->objects.front().body);
	BOOST_TEST(frame->objects.front().classification_likelihood == 0.25f);
	BOOST_TEST(before->objects.front().classification_likelihood == 1.0f);
	BOOST_TEST(before->objects.front().body.has_value());
	auto other = rules.Scenes()->Read("VideoSource0", "SiblingTracker", 0).frames.front();
	BOOST_TEST(other->objects.front().id == frame->objects.front().id);
	BOOST_TEST(other->objects.front().classification_likelihood == 1.0f);
	BOOST_TEST(scene::FrameXml(*other).get<int>("tt:Object.tt:Appearance.tt:HumanBody.bd:BodyMetric.bd:Height") == 175);
	auto xml = osrv::event::serialize_metadata(events, {}, {*frame});
	std::istringstream input(xml);
	ptree parsed;
	boost::property_tree::read_xml(input, parsed);
	BOOST_TEST(parsed.get<std::string>("tt:MetadataStream.tt:VideoAnalytics.tt:Frame.tt:Object.<xmlattr>.ObjectId") ==
						 "7");
	BOOST_TEST(parsed.get<std::string>(
								 "tt:MetadataStream.tt:VideoAnalytics.tt:Frame.tt:Object.tt:Appearance.tt:Class.tt:Type") == "Human");
	BOOST_TEST(parsed.get<float>("tt:MetadataStream.tt:VideoAnalytics.tt:Frame.tt:Object.tt:Appearance.tt:Class.tt:Type.<"
															 "xmlattr>.Likelihood") == 0.25f);
	BOOST_TEST(parsed.get<std::string>(
								 "tt:MetadataStream.tt:Event.wsnt:NotificationMessage.wsnt:Message.tt:Message.<xmlattr>.UtcTime") ==
						 frame->utc_time);
	std::ofstream("stage5_scene.xml") << xml;
}
BOOST_AUTO_TEST_CASE(analytics_and_module_selection_are_independent_of_event_filters)
{
	ptree config;
	config.put("Analytics", true);
	config.put("Events", false);
	auto settings = osrv::metadata::Compile(config);
	BOOST_TEST(settings->analytics);
	BOOST_TEST(settings->tracker);
	BOOST_TEST(!settings->events);
	config.add_child("AnalyticsModules", ptree{});
	BOOST_TEST(!osrv::metadata::Compile(config)->tracker);
	ptree module;
	module.put_value("SyntheticObjectTracker");
	config.get_child("AnalyticsModules").push_back({"", module});
	BOOST_TEST(osrv::metadata::Compile(config)->tracker);
	config.get_child("AnalyticsModules").front().second.put_value("unsupported");
	BOOST_CHECK_THROW(osrv::metadata::Compile(config), osrv::metadata::Fault);
}
BOOST_AUTO_TEST_CASE(modules_have_independent_snapshots_and_global_object_ids)
{
	Buffer buffer;
	auto tracker = buffer.Sample("source", {{"analytics", {}}}, "7", 0, 0, "2000-01-01T00:00:00Z", "Human");
	auto plate = buffer.Sample("source", {{"analytics", {}}}, "plate", 0, 0, "2000-01-01T00:00:01Z", "LicensePlate", {},
														 {}, osrv::scene::LprModule);
	auto face = buffer.Sample("source", {{"analytics", {}}}, "face", 0, 0, "2000-01-01T00:00:02Z", "HumanFace", {}, {},
														osrv::scene::FaceModule);
	BOOST_TEST(tracker != plate);
	BOOST_TEST(face != plate);
	BOOST_TEST(tracker != face);
	auto batch = buffer.Read("source", "analytics", 0);
	BOOST_REQUIRE(batch.frames.size() == 3u);
	for (const auto& frame : batch.frames)
	{
		BOOST_TEST(frame->objects.size() == 1u);
		BOOST_TEST(osrv::scene::FrameXml(*frame).get<std::string>("<xmlattr>.Source") == frame->module);
	}
	ptree config;
	config.put("Analytics", true);
	config.add_child("AnalyticsModules", ptree{}).push_back({"", ptree(osrv::scene::LprModule)});
	auto selected = osrv::metadata::Compile(config);
	BOOST_TEST(!selected->tracker);
	BOOST_TEST(selected->modules.size() == 1u);
	BOOST_TEST(selected->modules.contains(osrv::scene::LprModule));
}

BOOST_AUTO_TEST_SUITE_END()
