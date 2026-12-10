#include "PtzController.h"

#include "../utility/MediaProfilesManager.h"
#include <boost/property_tree/json_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <filesystem>
#include <format>
#include <openssl/sha.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace osrv::ptz
{
namespace
{
constexpr auto Tick = std::chrono::milliseconds(20);
constexpr auto CheckpointPeriod = std::chrono::seconds(2);
constexpr auto AxisNames = std::array{"pan", "tilt", "zoom"};

Tree WriteCoordinates(const Coordinates& position)
{
	Tree result;
	for (std::size_t i = 0; i < position.size(); ++i)
		result.put(AxisNames[i], position[i]);
	return result;
}

Coordinates ReadCoordinates(const Tree& values, const Limits& limits)
{
	Coordinates result{};
	for (std::size_t i = 0; i < result.size(); ++i)
	{
		result[i] = values.get<double>(AxisNames[i]);
		if (!limits[i].Contains(result[i]))
			throw std::invalid_argument("Coordinates are outside the current node ranges");
	}
	return result;
}
} // namespace

Controller::Controller(const Tree& nodes, Now clock, bool schedule, std::string statePath,
											 std::function<void(const std::string&)> log,
											 std::optional<std::map<std::string, Route>> startupRoutes, const Tree* initial)
		: now_(std::move(clock)), statePath_(std::move(statePath)), log_(std::move(log))
{
	for (const auto& [_, settings] : nodes)
	{
		auto& node = nodes_[settings.get<std::string>("token")];
		const auto& panTilt = NodeSpace(settings, AbsolutePanTilt);
		const auto& zoom = NodeSpace(settings, AbsoluteZoom);
		const Limits limits{ReadRange(panTilt.get_child("XRange")), ReadRange(panTilt.get_child("YRange")),
												ReadRange(zoom.get_child("XRange"))};
		node.physical = limits;
		node.token = settings.get<std::string>("token");
		node.channel = settings.get<std::string>("channel", "");
		const Tree empty;
		for (const auto& [unused, command] : settings.get_child("AuxiliaryCommands", empty))
		{
			node.commands.push_back(command.data());
			node.accessories.try_emplace(command.data().substr(0, command.data().find('|')), "Off");
		}
		node.maxTours = settings.get<int>("MaximumNumberOfPresetTours", 0);
		node.maxPresets = settings.get<int>("MaximumNumberOfPresets");
		node.homeSupported = settings.get<bool>("HomeSupported");
		node.fixedHome = settings.get<bool>("FixedHomePosition");
		for (std::size_t i = 0; i < limits.size(); ++i)
			node.position[i] = std::clamp(0.0, limits[i].min, limits[i].max);
		if (const auto start = settings.get_child_optional("StartingPosition"))
			node.position = ReadCoordinates(*start, limits);
		if (node.homeSupported)
		{
			if (const auto home = settings.get_child_optional("HomePosition"))
				node.home = ReadCoordinates(*home, limits);
			else if (node.fixedHome)
				node.home = node.position;
		}
	}
	const auto checkpointExists = Restore();
	lastCheckpoint_ = now_();
	if (startupRoutes || initial)
		InstallRoutes(std::move(startupRoutes).value_or(std::map<std::string, Route>{}),
									checkpointExists ? nullptr : initial);
	if (schedule)
		scheduler_ = std::thread([this] { Run(); });
}

Controller::~Controller()
{
	Shutdown();
}

void Controller::Shutdown()
{
	{
		std::lock_guard lock(mutex_);
		if (stopping_)
			return;
		stopping_ = true;
	}
	changed_.notify_one();
	if (scheduler_.joinable())
		scheduler_.join();
	std::lock_guard lock(mutex_);
	const auto now = now_();
	for (auto& [_, node] : nodes_)
	{
		Update(node, now);
		EndTour(node, true);
		node.axes = {};
	}
	settled_ = true;
	TryCheckpoint(now);
}

void Controller::Update(Node& node, Time now)
{
	const auto oldPosition = node.position;
	const auto wasMoving = Moving(node);
	for (std::size_t i = 0; i < node.axes.size(); ++i)
	{
		auto& axis = node.axes[i];
		if (axis.velocity == 0)
			continue;
		const auto elapsed = std::chrono::duration<double>(now - axis.started).count();
		if (elapsed >= axis.seconds)
		{
			node.position[i] = axis.target;
			axis.velocity = 0;
		}
		else
			node.position[i] = axis.start + axis.velocity * elapsed;
	}
	if (node.washingSince)
	{
		const auto elapsed = now - *node.washingSince;
		if (elapsed >= std::chrono::seconds(3))
		{
			node.washingSince.reset();
			node.accessories["tt:WashingProcedure"] = "Off";
			node.accessories["tt:Wiper"] = "Off";
			node.accessories["tt:Washer"] = "Off";
		}
		else if (elapsed >= std::chrono::seconds(1))
			node.accessories["tt:Washer"] = "Off";
	}
	ReportRecall(node);
	ReportMovement(node);
	dirty_ |= oldPosition != node.position;
	settled_ |= wasMoving && !Moving(node);
}

Snapshot Controller::Read(const std::string& token)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	const auto now = now_();
	Update(node, now);
	AdvanceTour(node, now);
	Snapshot result{node.position, {}, std::chrono::system_clock::now(), node.accessories, node.lastAuxiliary};
	result.recall = node.recall;
	result.washing = node.washingSince.has_value();
	if (node.execution)
	{
		result.tour = node.execution->token;
		result.tourProfile = node.tours.at(result.tour).profile;
		result.tourSpot = node.execution->spot;
		result.tourState = node.execution->paused ? "Paused" : "Touring";
		result.tourPhase = node.execution->paused ? "Paused" : node.execution->dwell ? "Dwell" : "Travel";
	}
	if (node.recalling)
		result.preset = node.recalling->token;
	else if (node.reached)
		result.preset = node.reached->token;
	for (std::size_t i = 0; i < node.axes.size(); ++i)
	{
		result.moving[i] = node.axes[i].velocity != 0;
		if (result.moving[i])
			result.motion[i] = node.axes[i].motion;
	}
	return result;
}

void Controller::Command(const std::string& token, const Move& move)
{
	std::lock_guard lock(mutex_);
	if (stopping_)
		throw std::runtime_error("PTZ controller is stopped");
	auto& node = nodes_.at(token);
	const auto now = now_();
	Update(node, now);
	const std::array selected{bool(move.values[0]), bool(move.values[1]), bool(move.values[2])};
	if (TourOverlaps(node, selected))
		EndTour(node, false);
	if (std::ranges::any_of(selected, std::identity{}))
		CancelRecall(node);
	Apply(node, move, now);
	ReportRecall(node);
	ReportMovement(node);
	TryCheckpoint(now);
}

void Controller::Apply(Node& node, const Move& move, Time now)
{
	const auto wasMoving = Moving(node);
	for (std::size_t i = 0; i < node.axes.size(); ++i)
	{
		if (!move.values[i])
			continue;
		const auto value = *move.values[i];
		const auto position = node.position[i];
		const auto& limit = move.limits[i];
		double target = value;
		if (move.kind == Motion::Relative)
			target = value == 0 ? position : std::clamp(position + value, limit.min, limit.max);
		else if (move.kind == Motion::Continuous)
		{
			const auto desired = position + value * move.timeout;
			// A configuration can be narrower than the position left by another profile.
			// A continuous command at or outside the limit stops movement in that direction.
			if (value > 0)
				target = std::max(position, std::min(desired, limit.max));
			else if (value < 0)
				target = std::min(position, std::max(desired, limit.min));
			else
				target = position;
		}
		const auto speed = move.kind == Motion::Continuous ? std::abs(value) : move.speed[i];
		auto& axis = node.axes[i];
		axis = {};
		if (target == position || speed == 0)
			continue;
		const auto delta = target - position;
		axis = {position, target, std::copysign(speed, delta), now, std::abs(delta) / speed, move.kind};
	}
	settled_ |= wasMoving && !Moving(node);
}

void Controller::Stop(const std::string& token, bool panTilt, bool zoom)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	const auto now = now_();
	Update(node, now);
	const auto wasMoving = Moving(node);
	if (TourOverlaps(node, {panTilt, panTilt, zoom}))
		EndTour(node, false);
	if (panTilt || zoom)
		CancelRecall(node);
	if (panTilt)
	{
		node.axes[0] = {};
		node.axes[1] = {};
	}
	if (zoom)
		node.axes[2] = {};
	ReportMovement(node);
	settled_ |= wasMoving && (panTilt || zoom);
	TryCheckpoint(now);
}

std::string Controller::Auxiliary(const std::string& token, const std::string& command, const std::string& profile)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	if (std::ranges::find(node.commands, command) == node.commands.end())
		throw ControlFault("ter:AuxiliaryDataNotSupported", "The requested auxiliary command is unavailable");
	const auto now = now_();
	Update(node, now);
	const auto split = command.find('|');
	const auto accessory = command.substr(0, split);
	const auto mode = command.substr(split + 1);
	node.accessories[accessory] = mode;
	node.lastAuxiliary = command;
	if (accessory == "tt:WashingProcedure")
	{
		const auto on = mode == "On";
		node.washingSince = on ? std::optional(now) : std::nullopt;
		node.accessories["tt:Wiper"] = mode;
		node.accessories["tt:Washer"] = mode;
	}
	event::NotificationMessage event;
	event.topic = "osrv:PTZ/Auxiliary";
	event.source_item_descriptions = {{"NodeToken", token}};
	if (const auto route = routes_.find(profile); route != routes_.end())
		event.video_source = route->second.source;
	event.data_simple_items = {{"Accessory", accessory}, {"Command", command}, {"Mode", mode}};
	Emit(std::move(event));
	return command;
}

bool Controller::Moving(const Node& node)
{
	return std::ranges::any_of(node.axes, [](const auto& axis) { return axis.velocity != 0; });
}

void Controller::Save()
{
	if (statePath_.empty())
		return;
	Tree root, nodes;
	root.put("version", 1);
	for (const auto& [token, node] : nodes_)
	{
		Tree entry, presets;
		entry.put("token", token);
		entry.put("channel", node.channel);
		entry.put_child("position", WriteCoordinates(node.position));
		if (node.home && !node.fixedHome)
			entry.put_child("home", WriteCoordinates(*node.home));
		for (const auto& [presetToken, preset] : node.presets)
		{
			Tree item;
			item.put("token", presetToken);
			item.put("name", preset.name);
			item.put_child("position", WriteCoordinates(preset.position));
			presets.push_back({"", std::move(item)});
		}
		if (!presets.empty())
			entry.put_child("presets", presets);
		Tree tours;
		for (const auto& [unused, tour] : node.tours)
			tours.push_back({"", WriteTourState(tour)});
		if (!tours.empty())
			entry.put_child("tours", tours);
		nodes.push_back({"", std::move(entry)});
	}
	root.put_child("nodes", nodes);
	std::ostringstream json;
	boost::property_tree::write_json(json, root);
	utility::media::ConfigsReaderWriter(statePath_).SaveJson(json.str());
	dirty_ = false;
	settled_ = false;
	lastCheckpoint_ = now_();
}

bool Controller::Restore()
{
	if (statePath_.empty())
		return false;
	try
	{
		if (std::filesystem::symlink_status(statePath_).type() == std::filesystem::file_type::not_found)
			return false;
		Tree root;
		boost::property_tree::read_json(statePath_, root);
		if (root.get<int>("version") != 1)
			throw std::invalid_argument("Unsupported PTZ state version");
		const Tree empty;
		for (const auto& [_, entry] : root.get_child("nodes", empty))
		{
			try
			{
				const auto found = nodes_.find(entry.get<std::string>("token"));
				if (found == nodes_.end() || found->second.channel != entry.get<std::string>("channel"))
					continue;
				auto restored = found->second;
				restored.position = ReadCoordinates(entry.get_child("position"), restored.physical);
				if (auto home = entry.get_child_optional("home"); home && restored.homeSupported && !restored.fixedHome)
					restored.home = ReadCoordinates(*home, restored.physical);
				for (const auto& [unused, item] : entry.get_child("presets", empty))
				{
					const auto presetToken = item.get<std::string>("token");
					if (presetToken.empty() || restored.presets.size() >= static_cast<std::size_t>(restored.maxPresets))
						break;
					restored.presets.emplace(presetToken, Preset{item.get<std::string>("name"),
																											 ReadCoordinates(item.get_child("position"), restored.physical)});
				}
				for (const auto& [unused, item] : entry.get_child("tours", empty))
				{
					auto tour = ReadTourState(item);
					restored.tours.emplace(tour.token, tour);
				}
				found->second = std::move(restored);
			}
			catch (const std::exception& error)
			{
				if (log_)
					log_(error.what());
			}
		}
	}
	catch (const std::exception& error)
	{
		if (log_)
			log_(error.what());
	}
	return true;
}

void Controller::LoadInitialState(const Tree& initial)
{
	try
	{
		const auto found = nodes_.find(initial.get<std::string>("token"));
		const auto channel = initial.get<std::string>("channel");
		if (found == nodes_.end() || channel.empty() || found->second.channel != channel)
			throw std::invalid_argument("The configured PTZ node and channel do not match an active node");
		auto candidate = found->second;
		const auto& presets = initial.get_child("presets");
		const auto& tours = initial.get_child("tours");
		if (std::ssize(presets) > candidate.maxPresets || std::ssize(tours) > candidate.maxTours)
			throw std::invalid_argument("The initial definitions exceed the node's preset or tour capacity");
		if (!presets.data().empty() || !tours.data().empty())
			throw std::invalid_argument("The initial presets and tours must be lists");
		std::set<std::string> names;
		for (const auto& [key, item] : presets)
		{
			const auto token = item.get<std::string>("token");
			const auto name = item.get<std::string>("name");
			if (!key.empty() || token.empty() || token.size() > 64 || name.size() > 64 ||
					(!name.empty() && !names.insert(name).second) || candidate.presets.contains(token))
				throw std::invalid_argument("An initial preset has an invalid or duplicate token or name");
			const auto position = ReadCoordinates(item.get_child("position"), candidate.physical);
			candidate.presets.emplace(token, Preset{name, position});
		}
		names.clear();
		bool automatic = false;
		for (const auto& [key, item] : tours)
		{
			item.get_child("spots");
			auto tour = ReadTourState(item);
			const auto route = routes_.find(tour.profile);
			if (route == routes_.end() || route->second.node != candidate.token)
				throw std::invalid_argument("An initial tour's profile does not use the configured PTZ node");
			if (!key.empty() || tour.name.size() > 64 || (!tour.name.empty() && !names.insert(tour.name).second) ||
					candidate.tours.contains(tour.token))
				throw std::invalid_argument("An initial tour has an invalid or duplicate token or name");
			if (tour.automatic && automatic)
				throw std::invalid_argument("Only one initial tour per node can start automatically");
			automatic |= tour.automatic;
			for (const auto& spot : tour.spots)
				if (bool(spot.speed[0]) != bool(spot.speed[1]))
					throw std::invalid_argument("An initial tour spot speed must specify both pan and tilt");
			ValidateTour(candidate, tour);
			auto token = tour.token;
			candidate.tours.emplace(std::move(token), std::move(tour));
		}
		dirty_ = !candidate.presets.empty() || !candidate.tours.empty();
		found->second = std::move(candidate);
	}
	catch (const std::exception& error)
	{
		if (log_)
			log_(std::string("Invalid InitialState: ") + error.what());
	}
}

void Controller::TryCheckpoint(Time now)
{
	if (!dirty_ || statePath_.empty() || (!settled_ && now - lastCheckpoint_ < CheckpointPeriod))
		return;
	try
	{
		Save();
	}
	catch (const std::exception& error)
	{
		if (log_)
			log_(error.what());
		lastCheckpoint_ = now;
		settled_ = false;
	}
}

void Controller::Checkpoint()
{
	std::lock_guard lock(mutex_);
	const auto now = now_();
	for (auto& [_, node] : nodes_)
		Update(node, now);
	settled_ = true;
	TryCheckpoint(now);
}

std::map<std::string, Preset> Controller::Presets(const std::string& token)
{
	std::lock_guard lock(mutex_);
	return nodes_.at(token).presets;
}

std::string Controller::DefinitionVersion(const Tree& definition)
{
	std::ostringstream encoded;
	boost::property_tree::write_json(encoded, definition, false);
	const auto bytes = encoded.str();
	unsigned char digest[SHA256_DIGEST_LENGTH];
	SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), digest);
	std::string version;
	for (const auto byte : digest)
		version += std::format("{:02x}", byte);
	return version;
}

std::string Controller::Version(const Preset& preset)
{
	auto definition = WriteCoordinates(preset.position);
	definition.put("name", preset.name);
	return DefinitionVersion(definition);
}

std::string Controller::SetPreset(const std::string& token, const std::optional<std::string>& preset,
																	const std::optional<std::string>& name, std::string_view expected)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	Update(node, now_());
	if (Moving(node))
		throw ControlFault("ter:MovingPTZ", "Wait for the PTZ unit to stop", true, "ter:Action");
	const auto key = preset ? *preset : boost::uuids::to_string(boost::uuids::random_generator()());
	auto candidate = node.presets;
	const auto found = candidate.find(key);
	if (!expected.empty() && (found == candidate.end() || Version(found->second) != expected))
		throw DefinitionConflict();
	if (preset && found == candidate.end())
		throw ControlFault("ter:NoToken", "The requested preset does not exist");
	if (!preset && candidate.size() >= static_cast<std::size_t>(node.maxPresets))
		throw ControlFault("ter:TooManyPresets", "The node has reached its preset capacity", true, "ter:Action");
	const auto presetName = name.value_or(found == candidate.end() ? std::string{} : found->second.name);
	if (!presetName.empty() && std::ranges::any_of(candidate, [&](const auto& item) {
				return item.first != key && item.second.name == presetName;
			}))
		throw ControlFault("ter:PresetExist", "The requested preset name is already in use");
	candidate[key] = Preset{presetName, node.position};
	node.presets.swap(candidate);
	try
	{
		for (const auto& [_, tour] : node.tours)
			ValidateTour(node, tour);
	}
	catch (...)
	{
		node.presets.swap(candidate);
		if (!expected.empty())
			throw;
		throw ControlFault("ter:Action", "The PTZ preset could not be saved", true, "ter:Action");
	}
	try
	{
		Save();
	}
	catch (...)
	{
		node.presets.swap(candidate);
		throw SaveFault("ter:Action", "The PTZ preset could not be saved");
	}
	return key;
}

void Controller::RemovePreset(const std::string& token, const std::string& preset, std::string_view expected)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	const auto found = node.presets.find(preset);
	if (!expected.empty() && (found == node.presets.end() || Version(found->second) != expected))
		throw DefinitionConflict();
	for (const auto& [_, tour] : node.tours)
		if (std::ranges::any_of(tour.spots, [&](const auto& spot) { return spot.preset == preset; }))
			throw ControlFault("ter:ConfigurationConflict", "A preset tour uses the preset", true, "ter:Action");
	auto candidate = node.presets;
	if (!candidate.erase(preset))
		throw ControlFault("ter:NoToken", "The requested preset does not exist");
	node.presets.swap(candidate);
	try
	{
		Save();
	}
	catch (...)
	{
		node.presets.swap(candidate);
		throw SaveFault("ter:Action", "The PTZ preset could not be removed");
	}
}

void Controller::Recall(const std::string& token, const std::optional<std::string>& preset, Move move,
												const std::string& profile)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	Coordinates target;
	std::string presetName;
	if (preset)
	{
		const auto found = node.presets.find(*preset);
		if (found == node.presets.end())
			throw ControlFault("ter:NoToken", "The requested preset does not exist");
		target = found->second.position;
		presetName = found->second.name;
	}
	else
	{
		if (!node.home)
			throw ControlFault("ter:NoHomePosition", "The node has no home position");
		target = *node.home;
	}
	for (std::size_t i = 0; i < target.size(); ++i)
	{
		if (!move.limits[i].Contains(target[i]))
			throw ControlFault("ter:InvalidPosition", "The saved position is outside the profile limits");
		move.values[i] = target[i];
	}
	const auto now = now_();
	Update(node, now);
	EndTour(node, false);
	CancelRecall(node);
	if (preset)
	{
		const auto route = routes_.find(profile);
		node.recalling = RecallContext{*preset, presetName, route == routes_.end() ? Route{} : route->second, target};
		node.recall = {*preset, presetName, profile, node.recall.sequence + 1, "Invoked"};
		PresetEvent(*node.recalling, "Invoked");
	}
	Apply(node, move, now);
	ReportRecall(node);
	ReportMovement(node);
	TryCheckpoint(now);
}

bool Controller::HasHome(const std::string& token)
{
	std::lock_guard lock(mutex_);
	return nodes_.at(token).home.has_value();
}

void Controller::SetHome(const std::string& token)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	if (node.fixedHome)
		throw ControlFault("ter:CannotOverwriteHome", "The home position is fixed", true, "ter:Action");
	if (!node.homeSupported)
		throw ControlFault("ter:NoHomePosition", "The node does not support a home position");
	Update(node, now_());
	auto previous = node.home;
	node.home = node.position;
	try
	{
		for (const auto& [_, tour] : node.tours)
			ValidateTour(node, tour);
		Save();
	}
	catch (...)
	{
		node.home = previous;
		throw ControlFault("ter:Action", "The home position could not be saved", true, "ter:Action");
	}
}

void Controller::Run()
{
	std::unique_lock lock(mutex_);
	while (!changed_.wait_for(lock, Tick, [this] { return stopping_; }))
	{
		const auto now = now_();
		for (auto& [_, node] : nodes_)
		{
			Update(node, now);
			AdvanceTour(node, now);
		}
		TryCheckpoint(now);
	}
}
} // namespace osrv::ptz
