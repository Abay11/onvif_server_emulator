#include "DeviceIo.h"

#include "../onvif_services/EventSource.h"
#include "MediaProfilesManager.h"

#include <algorithm>
#include <boost/asio/steady_timer.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <charconv>
#include <limits>
#include <set>
#include <sstream>

namespace osrv::device_io
{
namespace
{
namespace fs = std::filesystem;
using Tree = boost::property_tree::ptree;
using utility::media::ConfigsReaderWriter;
constexpr std::string_view InputPrefix = "digital_input";
constexpr std::string_view RelayPrefix = "relay_output";

Tree Read(const fs::path& path)
{
	Tree result;
	boost::property_tree::read_json(path.string(), result);
	return result;
}

void Validate(const Configuration& config)
{
	if (config.pendingInputs > Controller::MaxPorts || config.pendingRelays > Controller::MaxPorts ||
			config.inputs.size() > Controller::MaxPorts || config.relays.size() > Controller::MaxPorts)
		throw std::invalid_argument("Device I/O count exceeds " + std::to_string(Controller::MaxPorts));
	if (config.simulation.interval.count() < 1 || config.simulation.interval.count() > std::numeric_limits<int>::max())
		throw std::invalid_argument("Invalid Digital Input simulation interval");

	std::set<std::string> inputs;
	for (const auto& input : config.inputs)
		if (input.token.empty() || !inputs.insert(input.token).second)
			throw std::invalid_argument("Invalid or duplicate Digital Input token");
	std::set<std::string> relays;
	for (const auto& relay : config.relays)
	{
		if (relay.settings.mode == RelayMode::Monostable &&
				(relay.settings.delay < MinRelayDelay || relay.settings.delay > MaxRelayDelay))
			throw std::invalid_argument("Unsupported monostable relay delay");
		if (relay.token.empty() || !relays.insert(relay.token).second)
			throw std::invalid_argument("Invalid or duplicate Relay Output token");
		std::set<std::string> linked;
		for (const auto& input : relay.inputs)
			if (!inputs.contains(input) || !linked.insert(input).second)
				throw std::invalid_argument("Invalid or duplicate Digital Input link");
	}
}

void ReadInputs(Configuration& config, const Tree& tree)
{
	for (const auto& [key, input] : tree)
	{
		if (!key.empty())
			throw std::invalid_argument("Expected an array of Digital Inputs");
		const auto idleClosed = input.get_child_optional("IdleClosed");
		config.inputs.push_back({input.get<std::string>("Token"), input.get<bool>("InitialState"),
				input.get<bool>("GenerateEvent"), idleClosed && idleClosed->get_value<bool>()});
	}
}

void ReadRelays(Configuration& config, const Tree& tree, bool seed)
{
	for (const auto& [key, node] : tree)
	{
		if (!key.empty() || !node.data().empty())
			throw std::invalid_argument("Expected an array of Relay Outputs");
		Relay relay;
		relay.token = node.get<std::string>("Token");
		relay.settings = {node.get<bool>("Monostable") ? RelayMode::Monostable : RelayMode::Bistable,
											std::chrono::milliseconds(node.get<std::int64_t>("DelayMilliseconds")),
											node.get<bool>("IdleClosed")};
		if (seed && (relay.settings.delay.count() < 0 || relay.settings.delay > MaxRelayDelay))
			throw std::invalid_argument("Unsupported relay seed delay");
		if (!seed)
			if (const auto inputs = node.get_child_optional("Inputs"))
				for (const auto& [_, input] : *inputs)
					relay.inputs.push_back(input.get_value<std::string>());
		config.relays.push_back(std::move(relay));
	}
}
} // namespace

struct Controller::Timer
{
	explicit Timer(boost::asio::io_context& io) : timer(io)
	{
	}
	boost::asio::steady_timer timer;
};

Controller::Controller(const fs::path& directory, Time now) : path_(directory / "device_io_state.json")
{
	Load(directory);
	for (const auto& input : config_.inputs)
		inputs_.push_back({input.initial, {}, {}});
	relays_.resize(config_.relays.size());
	Refresh(now);
}

Controller::~Controller() = default;

template <typename Function> auto Controller::Invoke(Function function) -> std::invoke_result_t<Function>
{
	const auto locked = [&] {
		std::lock_guard lock(mutex_);
		return function();
	};
	if (auto source = executor_.lock())
		return source->Invoke(locked);
	return locked();
}

void Controller::Start(const std::shared_ptr<event::EventSource>& source, OnChange onChange)
{
	executor_ = source;
	Invoke([&] {
		timer_ = std::make_unique<Timer>(source->GetIoContext());
		onChange_ = std::move(onChange);
		for (auto& input : inputs_)
			input.automatic.reset();
		Refresh(Clock::now());
	});
}

void Controller::Shutdown()
{
	Invoke([&] {
		stopped_ = true;
		timer_.reset();
		onChange_ = {};
	});
}

std::shared_ptr<const Snapshot> Controller::GetSnapshot() const
{
	return snapshot_.load();
}

void Controller::Load(const fs::path& directory)
{
	const Tree empty;
	if (!fs::exists(fs::symlink_status(path_)))
	{
		const auto device = Read(directory / "device.config");
		const auto events = Read(directory / "event.config");
		ReadInputs(config_, device.get_child("DigitalInputs", empty));
		if (const auto relays = device.get_child_optional("RelayOutputs"))
		{
			if (!relays->data().empty())
				throw std::invalid_argument("Expected an array of Relay Outputs");
			ReadRelays(config_, *relays, true);
		}
		config_.pendingInputs = config_.inputs.size();
		config_.pendingRelays = config_.relays.size();
		config_.simulation = {events.get<bool>("DigitalInputsAlarm.Enabled", true),
													events.get<bool>("DigitalInputsAlarm.AutoGenerateEvents", true),
													std::chrono::seconds(events.get<int>("DigitalInputsAlarm.EventGenerationTimeout", 30))};
		// Reserve seed tokens that could otherwise be generated after retirement.
		const auto reserve = [this](std::string_view token, std::string_view prefix) {
			if (!token.starts_with(prefix))
				return;
			const auto suffix = token.substr(prefix.size());
			std::uint64_t index = 0;
			const auto parsed = std::from_chars(suffix.begin(), suffix.end(), index);
			if (parsed.ec == std::errc{} && parsed.ptr == suffix.end() && std::to_string(index) == suffix)
				nextToken_ = std::max(nextToken_, index < std::numeric_limits<std::uint64_t>::max() ? index + 1 : index);
		};
		for (const auto& input : config_.inputs)
			reserve(input.token, InputPrefix);
		for (const auto& relay : config_.relays)
			reserve(relay.token, RelayPrefix);
		Validate(config_);
		return;
	}

	const auto state = Read(path_);
	config_.revision = state.get<std::uint64_t>("Revision");
	config_.pendingInputs = state.get<std::size_t>("PendingInputs");
	config_.pendingRelays = state.get<std::size_t>("PendingRelays");
	nextToken_ = state.get<std::uint64_t>("NextToken");
	config_.simulation = {state.get<bool>("Simulation.Enabled"), state.get<bool>("Simulation.AutoGenerateEvents"),
												std::chrono::seconds(state.get<int>("Simulation.EventGenerationTimeout"))};
	ReadInputs(config_, state.get_child("Inputs", empty));
	ReadRelays(config_, state.get_child("Relays", empty), false);
	Validate(config_);
	if (config_.inputs.size() == config_.pendingInputs && config_.relays.size() == config_.pendingRelays)
		return;

	const auto allocate = [this](std::string_view prefix) {
		if (nextToken_ == std::numeric_limits<std::uint64_t>::max())
			throw std::overflow_error("Device I/O token space exhausted");
		return std::string(prefix) + std::to_string(nextToken_++);
	};
	if (config_.inputs.size() > config_.pendingInputs)
		config_.inputs.resize(config_.pendingInputs);
	while (config_.inputs.size() < config_.pendingInputs)
		config_.inputs.push_back({allocate(InputPrefix)});
	if (config_.relays.size() > config_.pendingRelays)
		config_.relays.resize(config_.pendingRelays);
	while (config_.relays.size() < config_.pendingRelays)
		config_.relays.push_back({allocate(RelayPrefix), {}, {}});
	for (auto& relay : config_.relays)
		std::erase_if(relay.inputs, [this](const auto& token) {
			return std::ranges::none_of(config_.inputs, [&](const auto& input) { return input.token == token; });
		});
	++config_.revision;
	Persist(config_);
}

Configuration Controller::GetConfiguration() const
{
	std::lock_guard lock(mutex_);
	return config_;
}

Configuration Controller::Save(std::uint64_t revision, std::size_t inputs, std::size_t relays,
															 const Simulation& simulation, const Wiring& wiring, Time now,
															 const RelaySettingsByToken& settings)
{
	return Invoke([&] {
		if (revision != config_.revision)
			throw Conflict();
		auto candidate = config_;
		candidate.pendingInputs = inputs;
		candidate.pendingRelays = relays;
		candidate.simulation = simulation;
		for (const auto& [token, linked] : wiring)
			candidate.relays[RelayIndex(token)].inputs = linked;
		for (const auto& [token, properties] : settings)
			candidate.relays[RelayIndex(token)].settings = properties;
		Commit(std::move(candidate), now);
		return config_;
	});
}

std::size_t Controller::RelayIndex(std::string_view token) const
{
	const auto relay = std::ranges::find(config_.relays, token, &Relay::token);
	if (relay == config_.relays.end())
		throw UnknownRelay();
	return relay - config_.relays.begin();
}

void Controller::SetRelaySettings(std::string_view token, RelaySettings settings, Time now)
{
	Invoke([&] {
		auto candidate = config_;
		candidate.relays[RelayIndex(token)].settings = settings;
		Commit(std::move(candidate), now);
	});
}

void Controller::SetInputIdleStates(const InputIdleStatesByToken& settings, Time now)
{
	Invoke([&] {
		auto candidate = config_;
		bool changed = false;
		for (const auto& [token, idleClosed] : settings)
		{
			const auto input = std::ranges::find(candidate.inputs, token, &Input::token);
			if (input == candidate.inputs.end())
				throw UnknownDigitalInput();
			if (idleClosed && *idleClosed != input->idleClosed)
			{
				input->idleClosed = *idleClosed;
				changed = true;
			}
		}
		if (changed)
			Commit(std::move(candidate), now);
	});
}

void Controller::Commit(Configuration candidate, Time now)
{
	Validate(candidate);
	++candidate.revision;
	Persist(candidate);
	if (config_.simulation.interval != candidate.simulation.interval)
		for (auto& input : inputs_)
			input.automatic.reset();
	for (std::size_t index = 0; index < relays_.size(); ++index)
	{
		const auto& settings = candidate.relays[index].settings;
		if (settings == config_.relays[index].settings)
			continue;
		auto& relay = relays_[index];
		relay.expiry.reset();
		if (relay.active && settings.mode == RelayMode::Monostable)
			relay.expiry = now + settings.delay;
	}
	config_ = std::move(candidate);
	Refresh(now);
}

void Controller::SetRelayState(std::string_view token, bool active, Time now)
{
	Invoke([&] {
		const auto index = RelayIndex(token);
		const auto& settings = config_.relays[index].settings;
		auto& relay = relays_[index];
		relay.active = active;
		relay.expiry.reset();
		if (active && settings.mode == RelayMode::Monostable)
			relay.expiry = now + settings.delay;
		Refresh(now);
	});
}

bool Controller::RunOnce(std::string_view token, Time now)
{
	return Invoke([&] {
		const auto state = GetSnapshot();
		const auto input = std::ranges::find(state->inputs, token, &InputState::token);
		if (input == state->inputs.end())
			throw std::invalid_argument("Unknown Digital Input token");
		if (input->active || stopped_)
			return false;
		inputs_[input - state->inputs.begin()].pulse = now + std::chrono::seconds(2);
		Refresh(now);
		return true;
	});
}

void Controller::Advance(Time now)
{
	Invoke([&] { AdvanceLocked(now); });
}

void Controller::AdvanceLocked(Time now)
{
	if (stopped_)
		return;
	for (auto& relay : relays_)
		if (relay.expiry && *relay.expiry <= now)
		{
			relay.expiry.reset();
			relay.active = false;
		}
	for (auto& input : inputs_)
	{
		if (input.pulse && *input.pulse <= now)
			input.pulse.reset();
		if (input.automatic && *input.automatic <= now)
		{
			input.automatic.reset();
			input.baseline = !input.baseline;
		}
	}
	Refresh(now);
}

void Controller::Refresh(Time now)
{
	std::map<std::string_view, bool> contacts;
	auto current = std::make_shared<Snapshot>();
	for (std::size_t index = 0; index < relays_.size(); ++index)
	{
		const auto& relay = config_.relays[index];
		const auto active = relays_[index].active;
		const auto closed = active != relay.settings.idleClosed;
		current->relays.push_back({relay.token, active, closed});
		for (const auto& token : relay.inputs)
			contacts[token] |= closed;
	}

	for (std::size_t index = 0; index < inputs_.size(); ++index)
	{
		auto& runtime = inputs_[index];
		const auto& input = config_.inputs[index];
		const auto contact = contacts.find(input.token);
		const bool wired = contact != contacts.end();
		const bool automatic =
				!wired && !runtime.pulse && input.automatic && config_.simulation.enabled && config_.simulation.automatic;
		if (!automatic)
			runtime.automatic.reset();
		else if (!runtime.automatic)
			runtime.automatic = now + config_.simulation.interval;
		const bool active = wired ? (contact->second != input.idleClosed) : runtime.baseline;
		current->inputs.push_back({input.token, runtime.pulse.has_value() || active, input.idleClosed});
	}
	const auto previous = snapshot_.exchange(current);
	if (onChange_)
		onChange_(*previous, *current);
	Schedule();
}

void Controller::Schedule()
{
	if (!timer_)
		return;
	auto next = Time::max();
	const auto consider = [&](std::optional<Time> time) {
		if (time)
			next = std::min(next, *time);
	};
	for (const auto& input : inputs_)
	{
		consider(input.automatic);
		consider(input.pulse);
	}
	for (const auto& relay : relays_)
		consider(relay.expiry);
	if (next == Time::max())
	{
		timer_->timer.cancel();
		return;
	}
	timer_->timer.expires_at(next);
	timer_->timer.async_wait([weak = weak_from_this()](const boost::system::error_code& error) {
		if (!error)
			if (auto controller = weak.lock())
				controller->Advance(Clock::now());
	});
}

void Controller::Persist(const Configuration& candidate) const
{
	Tree tree;
	tree.put("Revision", candidate.revision);
	tree.put("NextToken", nextToken_);
	tree.put("PendingInputs", candidate.pendingInputs);
	tree.put("PendingRelays", candidate.pendingRelays);
	tree.put("Simulation.Enabled", candidate.simulation.enabled);
	tree.put("Simulation.AutoGenerateEvents", candidate.simulation.automatic);
	tree.put("Simulation.EventGenerationTimeout", candidate.simulation.interval.count());
	Tree inputs;
	for (const auto& input : candidate.inputs)
	{
		Tree item;
		item.put("Token", input.token);
		item.put("InitialState", input.initial);
		item.put("GenerateEvent", input.automatic);
		item.put("IdleClosed", input.idleClosed);
		inputs.push_back({"", std::move(item)});
	}
	if (!inputs.empty())
		tree.put_child("Inputs", inputs);
	Tree relays;
	for (const auto& relay : candidate.relays)
	{
		Tree item;
		item.put("Token", relay.token);
		item.put("Monostable", relay.settings.mode == RelayMode::Monostable);
		item.put("DelayMilliseconds", relay.settings.delay.count());
		item.put("IdleClosed", relay.settings.idleClosed);
		Tree links;
		for (const auto& input : relay.inputs)
			links.push_back({"", Tree(input)});
		if (!links.empty())
			item.put_child("Inputs", links);
		relays.push_back({"", std::move(item)});
	}
	if (!relays.empty())
		tree.put_child("Relays", relays);
	std::ostringstream json;
	boost::property_tree::write_json(json, tree);
	ConfigsReaderWriter(path_.string()).SaveJson(json.str());
}
} // namespace osrv::device_io
