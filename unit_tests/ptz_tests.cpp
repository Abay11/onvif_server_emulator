#include "../onvif/PtzController.h"
#include "../utility/PtzInventory.h"
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <filesystem>
#include <fstream>

#include <boost/property_tree/json_parser.hpp>
#include <boost/test/unit_test.hpp>

namespace
{
osrv::ptz::Tree Load(const char* name)
{
	osrv::ptz::Tree result;
	boost::property_tree::read_json(std::string("../../server_configs/") + name, result);
	return result;
}
} // namespace

BOOST_AUTO_TEST_CASE(ptz_catalog_normalizes_legacy_and_channel_nodes)
{
	using namespace osrv::ptz;
	const auto ptz = Load("ptz.config");
	const auto legacy = Load("media_profiles.config");
	auto nodes = ptz.get_child("Nodes");
	auto& spaces = nodes.front().second.get_child("SupportedPTZSpaces");
	for (auto it = spaces.begin(); it != spaces.end();)
	{
		const auto name = it->second.get<std::string>("space");
		if (name.starts_with("Absolute") || name.starts_with("Relative"))
			it = spaces.erase(it);
		else
			++it;
	}
	auto config = legacy.get_child("PTZ").front().second;
	for (const auto& space : Spaces)
		if (space.defaultField)
			config.erase(space.defaultField);
	NormalizeNodes(nodes, legacy, false);
	NormalizeConfiguration(config, nodes.front().second, legacy.get_child("PTZConfigurationOptions").front().second);
	BOOST_CHECK_EQUAL(nodes.front().second.get_child("SupportedPTZSpaces").size(), 8);
	BOOST_CHECK_EQUAL(config.get<std::string>(Spaces[AbsolutePanTilt].defaultField), Spaces[AbsolutePanTilt].uri);

	auto channels = Load("channels.config").get_child("channels").front().second.get_child("media");
	const auto firstConfig = channels.get_child("PTZ").front().second;
	auto secondConfig = firstConfig;
	secondConfig.put("token", "SecondConfig");
	secondConfig.put("NodeToken", "SecondNode");
	channels.get_child("PTZ").push_back({"", secondConfig});
	auto secondOptions = channels.get_child("PTZConfigurationOptions").front().second;
	secondOptions.put("token", "SecondConfig");
	channels.get_child("PTZConfigurationOptions").push_back({"", secondOptions});

	nodes = ptz.get_child("Nodes");
	NormalizeNodes(nodes, channels, true);
	BOOST_CHECK_EQUAL(nodes.size(), 2);
	BOOST_CHECK_EQUAL(ByToken(nodes, "SecondNode").get_child("SupportedPTZSpaces").size(), 8);
	nodes = ptz.get_child("Nodes");
	BOOST_CHECK_THROW(NormalizeNodes(nodes, channels, false), std::invalid_argument);

	auto badConfig = firstConfig;
	badConfig.put("PanTiltLimits.Range.XRange.Max", -2);
	BOOST_CHECK_THROW(NormalizeConfiguration(badConfig, nodes.front().second,
																					 channels.get_child("PTZConfigurationOptions").front().second),
										std::invalid_argument);
	badConfig = firstConfig;
	badConfig.put("DefaultPTZTimeout", "PT101S");
	BOOST_CHECK_THROW(NormalizeConfiguration(badConfig, nodes.front().second,
																					 channels.get_child("PTZConfigurationOptions").front().second),
										std::invalid_argument);
}

namespace
{
osrv::ptz::Tree TestNodes()
{
	using namespace osrv::ptz;
	auto nodes = Load("ptz.config").get_child("Nodes");
	auto catalog = Load("media_profiles.config");
	auto config = catalog.get_child("PTZ").front().second;
	config.put("token", "SecondConfig");
	config.put("NodeToken", "SecondNode");
	catalog.get_child("PTZ").push_back({"", config});
	auto options = catalog.get_child("PTZConfigurationOptions").front().second;
	options.put("token", "SecondConfig");
	catalog.get_child("PTZConfigurationOptions").push_back({"", options});
	NormalizeNodes(nodes, catalog, true);
	return nodes;
}

constexpr auto FirstNode = "PTZNodeToken_1";
constexpr osrv::ptz::Limits TestLimits{{{-1, 1}, {-1, 1}, {0, 1}}};
constexpr auto MainProfile = "ProfileToken0";
constexpr auto SiblingProfile = "ProfileToken1";

osrv::ptz::Tree InitialStateNodes()
{
	auto nodes = TestNodes();
	nodes.front().second.put("channel", "Channel0");
	nodes.front().second.put("StartingPosition.pan", .125);
	nodes.front().second.put("StartingPosition.tilt", 0);
	nodes.front().second.put("StartingPosition.zoom", 0);
	nodes.back().second.put("channel", "Channel1");
	return nodes;
}

std::map<std::string, osrv::ptz::Route> StartupRoutes()
{
	const osrv::ptz::Route route{FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}};
	return {{MainProfile, route}, {SiblingProfile, route}};
}

struct StateDirectory
{
	std::filesystem::path path = std::filesystem::temp_directory_path() /
															 ("osrv-ptz-" + boost::uuids::to_string(boost::uuids::random_generator()()));
	StateDirectory() { std::filesystem::create_directory(path); }
	~StateDirectory()
	{
		std::error_code ignored;
		std::filesystem::remove_all(path, ignored);
	}
	std::string Checkpoint() const { return (path / "ptz_state.json").string(); }
};
} // namespace

BOOST_AUTO_TEST_CASE(ptz_initial_definitions_are_node_presets_and_one_profile_tour)
{
	using namespace osrv::ptz;
	const auto initial = Load("ptz.config").get_child("InitialState");
	const StateDirectory directory;
	const auto checkpoint = directory.Checkpoint();
	Controller controller(InitialStateNodes(), Controller::Clock::now, false, checkpoint, {}, StartupRoutes(), &initial);
	BOOST_CHECK(!std::filesystem::exists(checkpoint));
	const auto presets = controller.Presets(FirstNode);
	BOOST_REQUIRE_EQUAL(presets.size(), 5);
	const auto tours = controller.Tours(FirstNode, MainProfile);
	BOOST_REQUIRE_EQUAL(tours.size(), 1);
	BOOST_CHECK_EQUAL(tours.front().state, "Idle");
	BOOST_CHECK(!tours.front().current);
	const auto& tour = tours.front().definition;
	BOOST_CHECK_EQUAL(tour.token, "tour-1");
	BOOST_CHECK_EQUAL(tour.name, "Sequential Tour");
	BOOST_CHECK_EQUAL(tour.profile, MainProfile);
	BOOST_CHECK(!tour.automatic);
	BOOST_CHECK(!tour.backward);
	BOOST_REQUIRE(tour.repeats);
	BOOST_CHECK_EQUAL(*tour.repeats, 1);
	BOOST_REQUIRE_EQUAL(tour.spots.size(), presets.size());
	const std::array<double, 5> pans{-.5, -.25, 0, .25, .5};
	for (std::size_t i = 0; i < pans.size(); ++i)
	{
		const auto number = std::to_string(i + 1);
		const auto token = "preset-" + number;
		const auto& preset = presets.at(token);
		BOOST_CHECK_EQUAL(preset.name, "Preset " + number);
		BOOST_CHECK(preset.position == (Coordinates{pans[i], 0, .2}));
		const auto& spot = tour.spots[i];
		BOOST_REQUIRE(spot.preset);
		BOOST_CHECK_EQUAL(*spot.preset, token);
		BOOST_REQUIRE(spot.stay);
		BOOST_CHECK_EQUAL(*spot.stay, 1);
		BOOST_CHECK(spot.speed == AxisValues{});
	}
	BOOST_CHECK(controller.Tours(FirstNode, SiblingProfile).empty());
	BOOST_CHECK(controller.Presets("SecondNode").empty());
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).position[0], .125);
	BOOST_CHECK(!controller.HasHome(FirstNode));
	controller.Checkpoint();
	BOOST_CHECK(std::filesystem::exists(checkpoint));
}

BOOST_AUTO_TEST_CASE(ptz_incompatible_initial_definitions_are_rejected_together)
{
	using namespace osrv::ptz;
	const auto initial = Load("ptz.config").get_child("InitialState");
	const auto nodes = InitialStateNodes();
	const auto verifyRejected = [&](const Tree& input, const Tree& settings, std::map<std::string, Route> routes) {
		std::vector<std::string> errors;
		Controller controller(settings, Controller::Clock::now, false, {},
														[&](const std::string& error) { errors.push_back(error); }, std::move(routes), &input);
		BOOST_CHECK(controller.Presets(FirstNode).empty());
		BOOST_CHECK(controller.Tours(FirstNode, MainProfile).empty());
		BOOST_REQUIRE_EQUAL(errors.size(), 1);
		BOOST_CHECK(errors.front().starts_with("Invalid InitialState:"));
	};
	auto routes = StartupRoutes();
	routes.at(MainProfile).limits[0].max = .4;
	verifyRejected(initial, nodes, routes);
	routes = StartupRoutes();
	routes.at(MainProfile).node = "SecondNode";
	verifyRejected(initial, nodes, routes);
	auto limited = nodes;
	limited.front().second.put("MaximumNumberOfPresets", 4);
	verifyRejected(initial, limited, StartupRoutes());
	auto invalid = initial;
	invalid.get_child("presets").back().second.put("name", "Preset 1");
	verifyRejected(invalid, nodes, StartupRoutes());
	invalid = initial;
	invalid.get_child("tours").front().second.get_child("spots").back().second.put("preset", "missing");
	verifyRejected(invalid, nodes, StartupRoutes());

	Controller older(nodes, Controller::Clock::now, false, {}, {}, StartupRoutes());
	BOOST_CHECK(older.Presets(FirstNode).empty());
	BOOST_CHECK(older.Tours(FirstNode, MainProfile).empty());
}

BOOST_AUTO_TEST_CASE(ptz_initial_definitions_defer_to_saved_edits_and_deletions)
{
	using namespace osrv::ptz;
	const auto initial = Load("ptz.config").get_child("InitialState");
	const auto nodes = InitialStateNodes();
	const StateDirectory directory;
	const auto checkpoint = directory.Checkpoint();
	{
		Controller controller(nodes, Controller::Clock::now, false, checkpoint, {}, StartupRoutes(), &initial);
		controller.RemoveTour(FirstNode, MainProfile, "tour-1");
		BOOST_CHECK_EQUAL(controller.SetPreset(FirstNode, "preset-1", "Edited"), "preset-1");
		for (const auto* token : {"preset-2", "preset-3", "preset-4", "preset-5"})
			controller.RemovePreset(FirstNode, token);
	}
	{
		Controller controller(nodes, Controller::Clock::now, false, checkpoint, {}, StartupRoutes(), &initial);
		const auto presets = controller.Presets(FirstNode);
		BOOST_REQUIRE_EQUAL(presets.size(), 1);
		const auto& preset = presets.at("preset-1");
		BOOST_CHECK_EQUAL(preset.name, "Edited");
		BOOST_CHECK(preset.position == (Coordinates{.125, 0, 0}));
		BOOST_CHECK(controller.Tours(FirstNode, MainProfile).empty());
		controller.RemovePreset(FirstNode, "preset-1");
	}
	{
		Controller controller(nodes, Controller::Clock::now, false, checkpoint, {}, StartupRoutes(), &initial);
		BOOST_CHECK(controller.Presets(FirstNode).empty());
		BOOST_CHECK(controller.Tours(FirstNode, MainProfile).empty());
	}
}

BOOST_AUTO_TEST_CASE(ptz_existing_empty_or_unreadable_checkpoint_disables_initial_definitions)
{
	using namespace osrv::ptz;
	const auto initial = Load("ptz.config").get_child("InitialState");
	const auto nodes = InitialStateNodes();
	const StateDirectory directory;
	const auto checkpoint = directory.Checkpoint();
	const auto verify = [&](std::string_view contents, std::size_t expectedErrors) {
		std::ofstream(checkpoint) << contents;
		std::vector<std::string> errors;
		Controller controller(nodes, Controller::Clock::now, false, checkpoint,
														[&](const std::string& error) { errors.push_back(error); }, StartupRoutes(), &initial);
		BOOST_CHECK(controller.Presets(FirstNode).empty());
		BOOST_CHECK(controller.Tours(FirstNode, MainProfile).empty());
		BOOST_CHECK_EQUAL(errors.size(), expectedErrors);
	};
	verify(R"({"version":1,"nodes":[{"token":"PTZNodeToken_1","channel":"Channel0",
		"position":{"pan":0,"tilt":0,"zoom":0},"presets":[],"tours":[]}]})", 0);
	verify("{", 1);
}

BOOST_AUTO_TEST_CASE(ptz_axes_share_a_clock_and_replace_only_selected_motion)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	Controller controller(TestNodes(), [&] { return now; }, false);
	controller.Command(FirstNode, {Motion::Continuous, {.5, -.5, .25}, {}, TestLimits, 1});
	now += 500ms;
	const auto intermediate = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(intermediate.position[0], .25);
	BOOST_CHECK_EQUAL(intermediate.position[1], -.25);
	BOOST_CHECK_EQUAL(intermediate.position[2], .125);
	BOOST_CHECK(intermediate.PanTiltMoving() && intermediate.ZoomMoving());
	BOOST_CHECK_EQUAL(controller.Read("SecondNode").position[0], 0);
	controller.Command(FirstNode, {Motion::Relative, {.25, 0, std::nullopt}, {.5, .5, .5}, TestLimits});
	controller.Stop(FirstNode, false, false);
	now += 250ms;
	const auto replaced = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(replaced.position[0], .375);
	BOOST_CHECK_EQUAL(replaced.position[1], -.25);
	BOOST_CHECK_EQUAL(replaced.position[2], .1875);
	controller.Stop(FirstNode, true, false);
	now += 1s;
	const auto stopped = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(stopped.position[0], .375);
	BOOST_CHECK_EQUAL(stopped.position[2], .25);
	BOOST_CHECK(!stopped.PanTiltMoving() && !stopped.ZoomMoving());
	controller.Command(FirstNode, {Motion::Relative, {1, -1, 1}, {1, 1, 1}, TestLimits});
	now += 1s;
	const auto boundary = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(boundary.position[0], 1);
	BOOST_CHECK_EQUAL(boundary.position[1], -1);
	BOOST_CHECK_EQUAL(boundary.position[2], 1);
	controller.Command(FirstNode, {Motion::Absolute, {0, 0, 0}, {.5, .5, .5}, TestLimits});
	now += 500ms;
	controller.Shutdown();
	const auto shutdown = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(shutdown.position[0], .75);
	BOOST_CHECK(!shutdown.PanTiltMoving() && !shutdown.ZoomMoving());
}

BOOST_AUTO_TEST_CASE(ptz_checkpoint_and_presets_restore_with_identity_and_rollback)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	const auto directory = std::filesystem::temp_directory_path() /
												 ("osrv-ptz-" + boost::uuids::to_string(boost::uuids::random_generator()()));
	std::filesystem::create_directory(directory);
	struct Cleanup
	{
		std::filesystem::path path;
		~Cleanup()
		{
			std::error_code ignored;
			std::filesystem::remove_all(path, ignored);
		}
	} cleanup{directory};
	const auto state = (directory / "state.json").string();
	auto nodes = TestNodes();
	nodes.front().second.put("channel", "first");
	auto second = nodes.begin();
	++second;
	second->second.put("FixedHomePosition", true);
	second->second.put("HomePosition.pan", .5);
	second->second.put("HomePosition.tilt", 0);
	second->second.put("HomePosition.zoom", 0);
	Controller::Time now{};
	std::string preset, tourToken;
	const Route route{FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}};
	{
		Controller controller(nodes, [&] { return now; }, false, state);
		controller.Command(FirstNode, {Motion::Absolute, {.5, -.5, .5}, {1, 1, 1}, TestLimits});
		BOOST_CHECK_THROW(controller.SetPreset(FirstNode, {}, "Midway"), ControlFault);
		now += 1s;
		preset = controller.SetPreset(FirstNode, {}, "Stationary");
		BOOST_CHECK_EQUAL(controller.SetPreset(FirstNode, preset, "Renamed"), preset);
		BOOST_CHECK_THROW(controller.SetPreset(FirstNode, {}, "Renamed"), ControlFault);
		controller.SetHome(FirstNode);
		BOOST_CHECK_THROW(controller.SetHome("SecondNode"), ControlFault);
		controller.Routes({{"profile", route}});
		tourToken = controller.CreateTour(FirstNode, "profile");
		Tour tour;
		tour.token = tourToken;
		tour.profile = "profile";
		tour.automatic = true;
		TourSpot spot;
		spot.home = true;
		tour.spots = {spot};
		controller.ModifyTour(FirstNode, tour);
		controller.Recall("SecondNode", {}, {Motion::Absolute, {}, {1, 1, 1}, TestLimits});
		controller.Command(FirstNode, {Motion::Continuous, {-.5, 0, std::nullopt}, {}, TestLimits, 3});
		now += 500ms;
	}
	{
		Controller controller(nodes, [&] { return now; }, false, state);
		const auto sample = controller.Read(FirstNode);
		BOOST_CHECK_EQUAL(sample.position[0], .25);
		BOOST_CHECK(!sample.PanTiltMoving());
		BOOST_CHECK_EQUAL(controller.Presets(FirstNode).at(preset).name, "Renamed");
		controller.Routes({{"profile", route}});
		BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "profile", tourToken).state, "Touring");
		BOOST_CHECK(controller.GetTour(FirstNode, "profile", tourToken).definition.automatic);
		controller.Recall(FirstNode, {}, {Motion::Absolute, {}, {1, 1, 1}, TestLimits});
		now += 1s;
		BOOST_CHECK_EQUAL(controller.Read(FirstNode).position[0], .5);
	}
	nodes.front().second.put("channel", "replacement");
	Controller replacement(nodes, [&] { return now; }, false, state);
	BOOST_CHECK_EQUAL(replacement.Read(FirstNode).position[0], 0);
	BOOST_CHECK(replacement.Presets(FirstNode).empty());
	Controller failing(nodes, [&] { return now; }, false, (directory / "missing" / "state.json").string());
	failing.Routes({{"profile", route}});
	std::vector<osrv::event::NotificationMessage> emitted;
	failing.Observe([&](auto event) { emitted.push_back(event); });
	BOOST_CHECK_THROW(failing.CreateTour(FirstNode, "profile"), ControlFault);
	BOOST_CHECK(failing.Tours(FirstNode, "profile").empty());
	BOOST_CHECK(emitted.empty());
	BOOST_CHECK_THROW(failing.SetPreset(FirstNode, {}, "Uncommitted"), ControlFault);
	BOOST_CHECK(failing.Presets(FirstNode).empty());
}

BOOST_AUTO_TEST_CASE(ptz_tour_events_follow_committed_state_and_reject_foreign_tokens)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	Controller controller(TestNodes(), [&] { return now; }, false);
	const Route route{FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}};
	controller.Routes({{"profile", route}, {"other", route}});
	std::vector<osrv::event::NotificationMessage> events;
	controller.Observe([&](auto event) { events.push_back(event); });
	const auto preset = controller.SetPreset(FirstNode, {}, "Origin");
	const auto key = controller.CreateTour(FirstNode, "profile");
	BOOST_CHECK_THROW(controller.GetTour(FirstNode, "other", key), ControlFault);
	Tour tour;
	tour.token = key;
	tour.profile = "profile";
	tour.backward = true;
	tour.repeats = 4;
	tour.duration = 2.0;
	TourSpot origin;
	origin.preset = preset;
	origin.stay = 3;
	TourSpot target;
	target.position = {.5, -.5, 0};
	target.stay = .1;
	tour.spots = {origin, target};
	controller.ModifyTour(FirstNode, tour);
	const auto previous = events.size();
	tour.spots[0].preset = "foreign";
	BOOST_CHECK_THROW(controller.ModifyTour(FirstNode, tour), ControlFault);
	BOOST_CHECK_EQUAL(events.size(), previous);
	controller.OperateTour(FirstNode, "profile", key, "Start");
	now += 250ms;
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).position[0], .25);
	controller.OperateTour(FirstNode, "profile", key, "Pause");
	now += 5s;
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "profile", key).state, "Paused");
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).position[0], .25);
	controller.OperateTour(FirstNode, "profile", key, "Start");
	now += 300ms;
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "profile", key).state, "Touring");
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).position[0], .5);
	now += 200ms;
	controller.GetTour(FirstNode, "profile", key);
	now += 2s;
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "profile", key).state, "Idle");
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).position[0], 0);
	controller.RemoveTour(FirstNode, "profile", key);
	BOOST_CHECK_EQUAL(events.back().property_operation, "Deleted");
	controller.Shutdown();
}

BOOST_AUTO_TEST_CASE(ptz_auxiliary_modes_do_not_interrupt_motion)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	Controller controller(TestNodes(), [&] { return now; }, false);
	controller.Command(FirstNode, {Motion::Continuous, {.1, {}, {}}, {}, TestLimits, 9});
	for (const auto* command : CoreAuxiliaryCommands)
	{
		BOOST_CHECK_EQUAL(controller.Auxiliary(FirstNode, command), command);
		BOOST_CHECK(controller.Read(FirstNode).PanTiltMoving());
	}
	controller.Auxiliary(FirstNode, "tt:WashingProcedure|On");
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).accessories.at("tt:Washer"), "On");
	now += 2s;
	const auto rinsing = controller.Read(FirstNode);
	BOOST_CHECK(rinsing.washing);
	BOOST_CHECK_EQUAL(rinsing.accessories.at("tt:Washer"), "Off");
	BOOST_CHECK_EQUAL(rinsing.accessories.at("tt:Wiper"), "On");
	now += 2s;
	const auto washed = controller.Read(FirstNode);
	BOOST_CHECK(!washed.washing);
	BOOST_CHECK_EQUAL(washed.accessories.at("tt:Wiper"), "Off");
	BOOST_CHECK_EQUAL(washed.auxiliaryCommand, "tt:WashingProcedure|On");
	BOOST_CHECK_THROW(controller.Auxiliary(FirstNode, "tt:IRLamp|Invalid"), ControlFault);
	controller.Auxiliary(FirstNode, "tt:WashingProcedure|On");
	controller.Auxiliary(FirstNode, "tt:WashingProcedure|Off");
	now += 500ms;
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).accessories.at("tt:Wiper"), "Off");
}

BOOST_AUTO_TEST_CASE(ptz_recall_invoked_is_followed_by_reached_or_aborted)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	std::vector<std::string> seen;
	Controller controller(TestNodes(), [&] { return now; }, false);
	controller.Routes({{"profile", {FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}}}});
	controller.Observe([&](auto event) {
		if (event.topic.starts_with("tns1:PTZController/PTZPresets/"))
		{
			BOOST_CHECK_EQUAL(event.source_item_descriptions.front().second, "PTZ");
			BOOST_CHECK_EQUAL(event.video_source, "Source");
			seen.push_back(event.topic.substr(event.topic.find_last_of('/') + 1));
		}
	});
	const auto preset = controller.SetPreset(FirstNode, {}, "Origin");
	const Move target{Motion::Absolute, {.5, -.5, .5}, {1, 1, 1}, TestLimits};
	const Move recall{Motion::Absolute, {}, {1, 1, 1}, TestLimits};
	controller.Recall(FirstNode, preset, recall, "profile");
	const auto immediate = controller.Read(FirstNode).recall;
	BOOST_CHECK_EQUAL(immediate.token, preset);
	BOOST_CHECK_EQUAL(immediate.profile, "profile");
	BOOST_CHECK_EQUAL(immediate.outcome, "Reached");
	seen.clear();
	controller.Command(FirstNode, target);
	now += 1s;
	controller.Read(FirstNode);
	seen.clear();
	controller.Recall(FirstNode, preset, recall, "profile");
	now += 100ms;
	controller.Stop(FirstNode, true, true);
	const auto aborted = controller.Read(FirstNode).recall;
	BOOST_CHECK_EQUAL(aborted.outcome, "Aborted");
	BOOST_CHECK_EQUAL(aborted.sequence, immediate.sequence + 1);
	controller.Recall(FirstNode, preset, recall, "profile");
	now += 1s;
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).preset, preset);
	controller.Command(FirstNode, target);
	now += 100ms;
	const auto afterDeparture = controller.Read(FirstNode);
	BOOST_CHECK(afterDeparture.preset.empty());
	BOOST_CHECK_EQUAL(afterDeparture.recall.token, preset);
	BOOST_CHECK_EQUAL(afterDeparture.recall.outcome, "Reached");
	BOOST_CHECK_EQUAL(afterDeparture.recall.sequence, immediate.sequence + 2);
	const std::vector<std::string> expected{"Invoked", "Aborted", "Invoked", "Reached", "Left"};
	BOOST_CHECK_EQUAL_COLLECTIONS(seen.begin(), seen.end(), expected.begin(), expected.end());
}

BOOST_AUTO_TEST_CASE(ptz_forward_autostart_selection_and_detachment)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	Controller controller(TestNodes(), [&] { return now; }, false);
	const Route route{FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}};
	controller.Routes({{"profile", route}, {"other", route}});
	const auto first = controller.CreateTour(FirstNode, "profile");
	const auto second = controller.CreateTour(FirstNode, "other");
	Tour a, b;
	a.token = first;
	a.profile = "profile";
	a.automatic = true;
	TourSpot spot;
	spot.position = {.5, 0, std::nullopt};
	spot.stay = 2;
	a.spots = {spot};
	b = a;
	b.token = second;
	b.profile = "other";
	controller.ModifyTour(FirstNode, a);
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "profile", first).state, "Touring");
	controller.Stop(FirstNode, false, true);
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "profile", first).state, "Touring");
	controller.ModifyTour(FirstNode, b);
	BOOST_CHECK(!controller.GetTour(FirstNode, "profile", first).definition.automatic);
	BOOST_CHECK(controller.GetTour(FirstNode, "other", second).definition.automatic);
	BOOST_CHECK_THROW(controller.OperateTour(FirstNode, "other", second, "Start"), ControlFault);
	now += 250ms;
	controller.Routes({{"other", route}});
	BOOST_CHECK_THROW(controller.GetTour(FirstNode, "profile", first), ControlFault);
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "other", second).state, "Idle");
	controller.OperateTour(FirstNode, "other", second, "Start");
	now += 100ms;
	controller.OperateTour(FirstNode, "other", second, "Start");
	BOOST_CHECK(!controller.GetTour(FirstNode, "other", second).definition.automatic);
	controller.Stop(FirstNode, true, false);
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "other", second).state, "Idle");
}

BOOST_AUTO_TEST_CASE(ptz_zero_velocity_and_zoom_stop_leave_other_axes_running)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	Controller controller(TestNodes(), [&] { return now; }, false);
	controller.Command(FirstNode, {Motion::Continuous, {.25, .25, .25}, {}, TestLimits, 3});
	now += 500ms;
	controller.Stop(FirstNode, false, true);
	now += 500ms;
	auto sample = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(sample.position[0], .25);
	BOOST_CHECK_EQUAL(sample.position[2], .125);
	BOOST_CHECK(sample.PanTiltMoving() && !sample.ZoomMoving());
	controller.Command(FirstNode, {Motion::Continuous, {0, -.25, std::nullopt}, {}, TestLimits, 3});
	now += 500ms;
	sample = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(sample.position[0], .25);
	BOOST_CHECK_EQUAL(sample.position[1], .125);
	BOOST_CHECK(sample.PanTiltMoving() && !sample.ZoomMoving());
	controller.Stop(FirstNode, true, true);
	BOOST_CHECK(!controller.Read(FirstNode).PanTiltMoving());
}

BOOST_AUTO_TEST_CASE(ptz_snapshot_reports_tour_owner_and_spot_during_travel_and_dwell)
{
	using namespace osrv::ptz;
	using namespace std::chrono_literals;
	Controller::Time now{};
	Controller controller(TestNodes(), [&] { return now; }, false);
	controller.Routes({{"owner", {FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}}}});
	Tour draft;
	draft.profile = "owner";
	TourSpot spot;
	spot.position = {.5, 0, {}};
	spot.stay = 2;
	draft.spots = {spot};
	const auto token = controller.CreateTour(FirstNode, draft);
	controller.OperateTour(FirstNode, "owner", token, "Start");
	now += 250ms;
	const auto travel = controller.Read(FirstNode);
	BOOST_CHECK_EQUAL(travel.tour, token);
	BOOST_CHECK_EQUAL(travel.tourProfile, "owner");
	BOOST_REQUIRE(travel.tourSpot);
	BOOST_CHECK_EQUAL(*travel.tourSpot, 0);
	BOOST_CHECK_EQUAL(travel.tourPhase, "Travel");
	now += 250ms;
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).tourPhase, "Dwell");
	controller.OperateTour(FirstNode, "owner", token, "Pause");
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).tourPhase, "Paused");
	controller.OperateTour(FirstNode, "owner", token, "Start", true);
	BOOST_CHECK_EQUAL(controller.Read(FirstNode).tourPhase, "Dwell");
	controller.OperateTour(FirstNode, "owner", token, "Stop");
	BOOST_CHECK(controller.Read(FirstNode).tour.empty());
}

BOOST_AUTO_TEST_CASE(ptz_full_tour_and_versioned_edits_commit_atomically)
{
	using namespace osrv::ptz;
	auto nodes = TestNodes();
	nodes.front().second.put("MaximumNumberOfPresetTours", 2);
	const auto route = Route{FirstNode, "PTZ", "Source", TestLimits, {1, 1, 1}};
	Controller controller(nodes, Controller::Clock::now, false);
	controller.Routes({{"owner", route}, {"other", route}});
	const auto preset = controller.SetPreset(FirstNode, {}, "Origin");
	const auto version = Controller::Version(controller.Presets(FirstNode).at(preset));
	BOOST_CHECK_EQUAL(controller.SetPreset(FirstNode, preset, "Updated", version), preset);
	BOOST_CHECK_THROW(controller.RemovePreset(FirstNode, preset, version), DefinitionConflict);

	Tour draft;
	draft.profile = "owner";
	draft.automatic = true;
	TourSpot spot;
	spot.preset = "unknown";
	draft.spots = {spot};
	BOOST_CHECK_THROW(controller.CreateTour(FirstNode, draft), ControlFault);
	BOOST_CHECK(controller.Tours(FirstNode, "owner").empty());
	draft.spots.front().preset = preset;
	const auto token = controller.CreateTour(FirstNode, draft);
	auto stored = controller.GetTour(FirstNode, "owner", token).definition;
	BOOST_CHECK_EQUAL(stored.spots.size(), 1);
	const auto tourVersion = Controller::Version(stored);
	draft.profile = "other";
	const auto second = controller.CreateTour(FirstNode, draft);
	BOOST_CHECK(controller.GetTour(FirstNode, "other", second).definition.automatic);
	BOOST_CHECK_THROW(controller.ModifyTour(FirstNode, stored, tourVersion), DefinitionConflict);
	BOOST_CHECK_THROW(controller.RemoveTour(FirstNode, "owner", token, tourVersion), DefinitionConflict);
	BOOST_CHECK_THROW(controller.CreateTour(FirstNode, draft), ControlFault);
	stored = controller.GetTour(FirstNode, "owner", token).definition;
	BOOST_CHECK(!stored.automatic);
	stored.name = "Renamed";
	controller.ModifyTour(FirstNode, stored,
		Controller::Version(controller.GetTour(FirstNode, "owner", token).definition));
	BOOST_CHECK_EQUAL(controller.GetTour(FirstNode, "owner", token).definition.name, "Renamed");
	BOOST_CHECK_THROW(controller.RemovePreset(FirstNode, preset), ControlFault);

	const auto missing = std::filesystem::temp_directory_path() /
			boost::uuids::to_string(boost::uuids::random_generator()()) / "state.json";
	Controller failing(nodes, Controller::Clock::now, false, missing.string());
	failing.Routes({{"other", route}});
	draft.spots.front().preset.reset();
	draft.spots.front().home = true;
	if (!failing.HasHome(FirstNode))
	{
		draft.spots.front().home = false;
		draft.spots.front().position = {.5, 0, {}};
	}
	BOOST_CHECK_THROW(failing.CreateTour(FirstNode, draft), SaveFault);
	BOOST_CHECK(failing.Tours(FirstNode, "other").empty());
	BOOST_CHECK(failing.Read(FirstNode).tour.empty());
}
