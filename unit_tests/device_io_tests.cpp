#include "../utility/DeviceIo.h"

#include <barrier>
#include <boost/test/unit_test.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <fstream>
#include <memory>
#include <thread>

namespace
{
namespace fs = std::filesystem;
using namespace osrv::device_io;

struct IoDirectory
{
	const fs::path directory =
			fs::temp_directory_path() / ("osrv-device-io-" + boost::uuids::to_string(boost::uuids::random_generator()()));

	IoDirectory()
	{
		fs::create_directory(directory);
		std::ofstream(directory / "device.config") << R"({"DigitalInputs":[
			{"Token":"legacy.input","InitialState":true,"GenerateEvent":false},
			{"Token":"digital_input8","InitialState":false,"GenerateEvent":true}]})";
		std::ofstream(directory / "event.config") << R"({"DigitalInputsAlarm":{
			"Enabled":false,"AutoGenerateEvents":false,"EventGenerationTimeout":9}})";
	}

	~IoDirectory()
	{
		std::error_code ignored;
		fs::remove_all(directory, ignored);
	}
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(DeviceIo, IoDirectory)

BOOST_AUTO_TEST_CASE(legacy_bootstrap_and_zero_inventory)
{
	Controller controller(directory);
	auto config = controller.GetConfiguration();
	BOOST_REQUIRE_EQUAL(config.inputs.size(), 2);
	BOOST_CHECK_EQUAL(config.inputs[0].token, "legacy.input");
	BOOST_CHECK(config.inputs[0].initial);
	BOOST_CHECK(!config.inputs[0].automatic);
	BOOST_CHECK_EQUAL(config.inputs[1].token, "digital_input8");
	BOOST_CHECK(config.inputs[1].automatic);
	BOOST_CHECK(config.relays.empty());
	BOOST_CHECK(!config.simulation.enabled);
	BOOST_CHECK(!config.simulation.automatic);
	BOOST_CHECK_EQUAL(config.simulation.interval.count(), 9);

	config = controller.Save(config.revision, 0, 0, config.simulation, {});
	BOOST_CHECK_EQUAL(config.inputs.size(), 2);
	BOOST_CHECK_EQUAL(config.pendingInputs, 0);
	config = Controller(directory).GetConfiguration();
	BOOST_CHECK(config.inputs.empty());
	BOOST_CHECK(config.relays.empty());
	BOOST_CHECK_EQUAL(Controller(directory).GetConfiguration().revision, config.revision);
}

BOOST_AUTO_TEST_CASE(count_changes_keep_survivors_and_retire_removed_tokens)
{
	auto controller = std::make_unique<Controller>(directory);
	auto config = controller->GetConfiguration();
	config = controller->Save(config.revision, 3, 2, config.simulation, {});
	BOOST_CHECK_EQUAL(config.inputs.size(), 2);
	BOOST_CHECK(config.relays.empty());
	controller = std::make_unique<Controller>(directory);
	config = controller->GetConfiguration();
	BOOST_REQUIRE_EQUAL(config.inputs.size(), 3);
	BOOST_REQUIRE_EQUAL(config.relays.size(), 2);
	const auto firstRelay = config.relays[0].token;
	const auto retiredRelay = config.relays[1].token;
	const auto retiredInput = config.inputs[2].token;
	config = controller->Save(config.revision, 1, 1, config.simulation,
														{{firstRelay, {config.inputs[0].token, retiredInput}}});
	BOOST_CHECK_EQUAL(config.relays[0].inputs.size(), 2);
	controller = std::make_unique<Controller>(directory);
	config = controller->GetConfiguration();
	BOOST_REQUIRE_EQUAL(config.inputs.size(), 1);
	BOOST_REQUIRE_EQUAL(config.relays.size(), 1);
	BOOST_REQUIRE_EQUAL(config.relays[0].inputs.size(), 1);
	BOOST_CHECK_EQUAL(config.relays[0].inputs[0], "legacy.input");
	controller->Save(config.revision, 3, 2, config.simulation, {});
	config = Controller(directory).GetConfiguration();
	BOOST_REQUIRE_EQUAL(config.inputs.size(), 3);
	BOOST_REQUIRE_EQUAL(config.relays.size(), 2);
	BOOST_CHECK_EQUAL(config.inputs[0].token, "legacy.input");
	BOOST_CHECK_EQUAL(config.relays[0].token, firstRelay);
	BOOST_CHECK_NE(config.relays[1].token, retiredRelay);
	for (const auto& input : config.inputs)
	{
		BOOST_CHECK_NE(input.token, retiredInput);
		BOOST_CHECK_NE(input.token, "digital_input8");
	}
}

BOOST_AUTO_TEST_CASE(bundled_relay_seeds_are_reserved_and_saved_zero_takes_precedence)
{
	fs::copy_file("../../server_configs/device.config", directory / "device.config", fs::copy_options::overwrite_existing);
	Controller seeded(directory);
	auto config = seeded.GetConfiguration();
	BOOST_REQUIRE_EQUAL(config.relays.size(), 2);
	BOOST_CHECK_EQUAL(config.pendingRelays, 2);
	BOOST_CHECK_EQUAL(config.relays[0].token, "relay_output0");
	BOOST_CHECK_EQUAL(config.relays[1].token, "relay_output1");
	for (const auto& relay : config.relays)
	{
		BOOST_CHECK(relay.settings.mode == RelayMode::Bistable);
		BOOST_CHECK(!relay.settings.idleClosed);
		BOOST_CHECK(relay.inputs.empty());
	}
	seeded.Save(config.revision, config.pendingInputs, 0, config.simulation, {});
	Controller empty(directory);
	config = empty.GetConfiguration();
	BOOST_CHECK(config.relays.empty());
	BOOST_CHECK_EQUAL(config.pendingRelays, 0);
	BOOST_CHECK(Controller(directory).GetConfiguration().relays.empty());
	empty.Save(config.revision, config.pendingInputs, 2, config.simulation, {});
	config = Controller(directory).GetConfiguration();
	BOOST_REQUIRE_EQUAL(config.relays.size(), 2);
	for (const auto& relay : config.relays)
	{
		BOOST_CHECK_NE(relay.token, "relay_output0");
		BOOST_CHECK_NE(relay.token, "relay_output1");
	}
}

BOOST_AUTO_TEST_CASE(invalid_relay_seeds_are_rejected)
{
	const auto reject = [this](const char* json) {
		std::ofstream(directory / "device.config") << json;
		BOOST_CHECK_THROW(Controller{directory}, std::invalid_argument);
	};
	reject(R"({"RelayOutputs":[{"Token":"r","Monostable":true,"DelayMilliseconds":0,"IdleClosed":false}]})");
	reject(R"({"RelayOutputs":[
		{"Token":"r","Monostable":false,"DelayMilliseconds":0,"IdleClosed":false},
		{"Token":"r","Monostable":false,"DelayMilliseconds":0,"IdleClosed":true}]})");
}

BOOST_AUTO_TEST_CASE(concurrent_saves_and_persistence_failure)
{
	Controller controller(directory);
	const auto config = controller.GetConfiguration();
	std::barrier start(2);
	bool committed[2]{};
	bool conflicted[2]{};
	std::jthread writers[2];
	for (std::size_t index = 0; index < 2; ++index)
		writers[index] = std::jthread([&, index] {
			start.arrive_and_wait();
			try
			{
				controller.Save(config.revision, index, 0, config.simulation, {});
				committed[index] = true;
			}
			catch (const Conflict&)
			{
				conflicted[index] = true;
			}
		});
	for (auto& writer : writers)
		writer.join();
	BOOST_CHECK_NE(committed[0], committed[1]);
	BOOST_CHECK_NE(conflicted[0], conflicted[1]);

	const auto saved = controller.GetConfiguration();
	const auto state = directory / "device_io_state.json";
	const auto backup = directory / "saved.json";
	fs::rename(state, backup);
	fs::create_directory(state);
	BOOST_CHECK_THROW(controller.Save(saved.revision, 4, 2, saved.simulation, {}), std::exception);
	const auto current = controller.GetConfiguration();
	BOOST_CHECK_EQUAL(current.revision, saved.revision);
	BOOST_CHECK_EQUAL(current.pendingInputs, saved.pendingInputs);
	BOOST_CHECK_EQUAL(current.pendingRelays, saved.pendingRelays);
	fs::remove(state);
	fs::rename(backup, state);
	BOOST_CHECK_EQUAL(Controller(directory).GetConfiguration().pendingInputs, saved.pendingInputs);
}

BOOST_AUTO_TEST_CASE(input_idle_states_commit_as_one_update)
{
	const auto path = directory / "device_io_state.json";
	std::ofstream(path) << R"({
		"Revision": 0, "NextToken": 9, "PendingInputs": 2, "PendingRelays": 1,
		"Simulation": {"Enabled": false, "AutoGenerateEvents": false, "EventGenerationTimeout": 9},
		"Inputs": [
			{"Token": "legacy.input", "InitialState": false, "GenerateEvent": false},
			{"Token": "digital_input8", "InitialState": false, "GenerateEvent": false}
		],
		"Relays": [{"Token": "relay", "Monostable": false, "DelayMilliseconds": 1000,
			"IdleClosed": false, "Inputs": ["legacy.input", "digital_input8"]}]
	})";
	Controller controller(directory);
	BOOST_CHECK(!controller.GetSnapshot()->inputs[0].idleClosed);
	BOOST_CHECK(!controller.GetSnapshot()->inputs[0].active);
	controller.SetRelayState("relay", true);
	BOOST_CHECK(controller.GetSnapshot()->inputs[0].active);

	controller.SetInputIdleStates({{"legacy.input", true}, {"digital_input8", true}});
	const auto saved = controller.GetSnapshot();
	BOOST_CHECK(saved->inputs[0].idleClosed);
	BOOST_CHECK(saved->inputs[1].idleClosed);
	BOOST_CHECK(!saved->inputs[0].active);
	BOOST_CHECK_EQUAL(controller.GetConfiguration().revision, 1);
	controller.SetInputIdleStates({{"legacy.input", true}, {"digital_input8", std::nullopt}});
	BOOST_CHECK(controller.GetSnapshot() == saved);
	BOOST_CHECK_EQUAL(controller.GetConfiguration().revision, 1);
	BOOST_CHECK_THROW(controller.SetInputIdleStates({{"digital_input8", false}, {"missing", std::nullopt}}),
			UnknownDigitalInput);
	BOOST_CHECK(controller.GetSnapshot() == saved);

	const auto backup = directory / "saved.json";
	fs::rename(path, backup);
	fs::create_directory(path);
	BOOST_CHECK_THROW(controller.SetInputIdleStates({{"legacy.input", false}}), std::exception);
	BOOST_CHECK(controller.GetSnapshot() == saved);
	BOOST_CHECK_EQUAL(controller.GetConfiguration().revision, 1);
	fs::remove(path);
	fs::rename(backup, path);

	const auto restarted = Controller(directory).GetSnapshot();
	BOOST_CHECK(restarted->inputs[0].idleClosed);
	BOOST_CHECK(restarted->inputs[0].active);
	BOOST_CHECK(restarted->inputs[1].idleClosed);
	BOOST_CHECK(restarted->inputs[1].active);
}

BOOST_AUTO_TEST_CASE(contacts_fan_out_and_rewire_while_closed)
{
	const Controller::Time now{};
	{
		Controller seed(directory, now);
		const auto config = seed.GetConfiguration();
		seed.Save(config.revision, 3, 2, config.simulation, {}, now);
	}
	Controller controller(directory, now);
	auto config = controller.GetConfiguration();
	const auto first = config.relays[0].token;
	const auto second = config.relays[1].token;
	const auto input0 = config.inputs[0].token;
	const auto input1 = config.inputs[1].token;
	controller.SetRelayState(first, true, now);
	auto state = controller.GetSnapshot();
	BOOST_CHECK(state->relays[0].active);
	BOOST_CHECK(state->relays[0].closed);
	BOOST_CHECK(!state->inputs[1].active);

	config =
			controller.Save(config.revision, 3, 2, config.simulation, {{first, {input0, input1}}, {second, {input1}}}, now);
	state = controller.GetSnapshot();
	BOOST_CHECK(state->inputs[0].active);
	BOOST_CHECK(state->inputs[1].active);
	BOOST_CHECK(!state->inputs[2].active);
	controller.SetRelayState(second, true, now);
	controller.SetRelayState(first, false, now);
	state = controller.GetSnapshot();
	BOOST_CHECK(!state->inputs[0].active);
	BOOST_CHECK(state->inputs[1].active);

	RelaySettings normallyClosed;
	normallyClosed.idleClosed = true;
	controller.SetRelaySettings(first, normallyClosed, now);
	controller.SetRelayState(second, false, now);
	state = controller.GetSnapshot();
	BOOST_CHECK(!state->relays[0].active);
	BOOST_CHECK(state->relays[0].closed);
	BOOST_CHECK(state->inputs[0].active);
	BOOST_CHECK(state->inputs[1].active);
	controller.SetRelayState(first, true, now);
	controller.Advance(now + std::chrono::hours(1));
	state = controller.GetSnapshot();
	BOOST_CHECK(state->relays[0].active);
	BOOST_CHECK(!state->relays[0].closed);
	BOOST_CHECK(!state->inputs[0].active);
	BOOST_CHECK(!state->inputs[1].active);
}

BOOST_AUTO_TEST_CASE(timer_refresh_cancellation_overlap_and_shutdown)
{
	using namespace std::chrono_literals;
	const Controller::Time now{};
	{
		Controller seed(directory, now);
		const auto config = seed.GetConfiguration();
		seed.Save(config.revision, 2, 1, config.simulation, {}, now);
	}
	Controller controller(directory, now);
	auto config = controller.GetConfiguration();
	const auto relay = config.relays.front().token;
	const auto input = config.inputs[1].token;
	config = controller.Save(config.revision, 2, 1, config.simulation, {{relay, {input}}}, now);
	controller.SetRelaySettings(relay, {RelayMode::Monostable, 2s, false}, now);
	BOOST_CHECK(controller.RunOnce(input, now));
	BOOST_CHECK(!controller.RunOnce(input, now));
	controller.SetRelayState(relay, true, now + 1s);
	controller.SetRelayState(relay, true, now + 2s);
	controller.Advance(now + 3s);
	BOOST_CHECK(controller.GetSnapshot()->inputs[1].active);
	BOOST_CHECK(controller.GetSnapshot()->relays[0].active);
	controller.Advance(now + 4s);
	BOOST_CHECK(!controller.GetSnapshot()->inputs[1].active);
	BOOST_CHECK(!controller.GetSnapshot()->relays[0].active);

	controller.SetRelayState(relay, true, now + 5s);
	controller.SetRelayState(relay, false, now + 6s);
	controller.SetRelayState(relay, true, now + 6500ms);
	controller.Advance(now + 7s);
	BOOST_CHECK(controller.GetSnapshot()->relays[0].active);
	controller.SetRelaySettings(relay, {RelayMode::Bistable, 1s, false}, now + 8s);
	controller.Advance(now + 10s);
	BOOST_CHECK(controller.GetSnapshot()->relays[0].active);

	controller.SetRelaySettings(relay, {RelayMode::Monostable, 1s, false}, now + 11s);
	controller.Shutdown();
	controller.Advance(now + 20s);
	BOOST_CHECK(controller.GetSnapshot()->relays[0].active);
	BOOST_CHECK(!controller.RunOnce(input, now + 21s));
}

BOOST_AUTO_TEST_CASE(periodic_simulation_waits_for_manual_pulses_and_unwired_inputs)
{
	using namespace std::chrono_literals;
	const Controller::Time now{};
	{
		Controller seed(directory, now);
		const auto config = seed.GetConfiguration();
		seed.Save(config.revision, 2, 1, {true, true, 1s}, {}, now);
	}
	Controller controller(directory, now);
	auto config = controller.GetConfiguration();
	const auto relay = config.relays.front().token;
	const auto input = config.inputs[1].token;
	BOOST_CHECK(controller.RunOnce(input, now));
	controller.Advance(now + 2s);
	BOOST_CHECK(!controller.GetSnapshot()->inputs[1].active);
	controller.Advance(now + 3s);
	BOOST_CHECK(controller.GetSnapshot()->inputs[1].active);
	BOOST_CHECK(controller.GetSnapshot()->inputs[0].active);

	config = controller.Save(config.revision, 2, 1, config.simulation, {{relay, {input}}}, now + 3s);
	controller.Advance(now + 20s);
	BOOST_CHECK(!controller.GetSnapshot()->inputs[1].active);
	controller.Save(config.revision, 2, 1, config.simulation, {{relay, {}}}, now + 20s);
	BOOST_CHECK(controller.GetSnapshot()->inputs[1].active);
	controller.Advance(now + 21s);
	BOOST_CHECK(!controller.GetSnapshot()->inputs[1].active);
}

BOOST_AUTO_TEST_SUITE_END()
