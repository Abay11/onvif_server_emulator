#include "PtzController.h"

#include <algorithm>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

namespace osrv::ptz
{
namespace
{
void Require(bool condition, const char* message = "The preset tour parameters are invalid")
{
	if (!condition)
		throw ControlFault("ter:InvalidPresetTour", message);
}

double Elapsed(Controller::Time start, Controller::Time end)
{
	return std::chrono::duration<double>(end - start).count();
}

template <typename T> std::optional<T> OptionalStateValue(const Tree& state, const Tree::path_type& path)
{
	if (const auto entry = state.get_child_optional(path))
	{
		if (!entry->empty())
			throw std::invalid_argument("A tour setting must be a scalar value");
		return entry->get_value<T>();
	}
	return std::nullopt;
}
} // namespace

Tree Controller::WriteTourState(const Tour& tour)
{
	Tree result;
	result.put("token", tour.token);
	result.put("profile", tour.profile);
	result.put("name", tour.name);
	result.put("automatic", tour.automatic);
	result.put("backward", tour.backward);
	if (tour.repeats)
		result.put("repeats", *tour.repeats);
	if (tour.duration)
		result.put("duration", *tour.duration);
	Tree spots;
	for (const auto& spot : tour.spots)
	{
		Tree item;
		if (spot.preset)
			item.put("preset", *spot.preset);
		if (spot.home)
			item.put("home", true);
		if (spot.stay)
			item.put("stay", *spot.stay);
		for (std::size_t i = 0; i < spot.position.size(); ++i)
		{
			if (spot.position[i])
				item.put("position." + std::to_string(i), *spot.position[i]);
			if (spot.speed[i])
				item.put("speed." + std::to_string(i), *spot.speed[i]);
		}
		spots.push_back({"", std::move(item)});
	}
	if (!spots.empty())
		result.put_child("spots", spots);
	return result;
}

Tour Controller::ReadTourState(const Tree& state)
{
	Tour tour;
	tour.token = state.get<std::string>("token");
	tour.profile = state.get<std::string>("profile");
	tour.name = state.get<std::string>("name");
	tour.automatic = state.get<bool>("automatic");
	tour.backward = state.get<bool>("backward");
	tour.repeats = OptionalStateValue<int>(state, "repeats");
	tour.duration = OptionalStateValue<double>(state, "duration");
	const Tree empty;
	const auto& spots = state.get_child("spots", empty);
	Require(spots.data().empty(), "The tour spots must be a list");
	for (const auto& [key, item] : spots)
	{
		Require(key.empty(), "The tour spots must be a list");
		TourSpot spot;
		spot.preset = OptionalStateValue<std::string>(item, "preset");
		spot.home = OptionalStateValue<bool>(item, "home").value_or(false);
		spot.stay = OptionalStateValue<double>(item, "stay");
		for (std::size_t i = 0; i < spot.position.size(); ++i)
		{
			spot.position[i] = OptionalStateValue<double>(item, "position." + std::to_string(i));
			spot.speed[i] = OptionalStateValue<double>(item, "speed." + std::to_string(i));
		}
		tour.spots.push_back(spot);
	}
	return tour;
}

const Tour& Controller::FindTour(const Node& node, const std::string& profile, const std::string& token)
{
	const auto found = node.tours.find(token);
	if (found == node.tours.end() || found->second.profile != profile)
		throw ControlFault("ter:NoToken", "The requested preset tour does not exist for the profile");
	return found->second;
}

TourStatus Controller::Status(const Node& node, const Tour& tour)
{
	if (!node.execution || node.execution->token != tour.token)
		return {tour, "Idle", {}};
	return {tour, node.execution->paused ? "Paused" : "Touring", node.execution->spot};
}

std::vector<TourStatus> Controller::Tours(const std::string& token, const std::string& profile)
{
	std::lock_guard lock(mutex_);
	auto& node = nodes_.at(token);
	const auto now = now_();
	Update(node, now);
	AdvanceTour(node, now);
	std::vector<TourStatus> result;
	for (const auto& [_, tour] : node.tours)
		if (tour.profile == profile)
			result.push_back(Status(node, tour));
	return result;
}

TourStatus Controller::GetTour(const std::string& node, const std::string& profile, const std::string& token)
{
	std::lock_guard lock(mutex_);
	auto& state = nodes_.at(node);
	const auto now = now_();
	Update(state, now);
	AdvanceTour(state, now);
	return Status(state, FindTour(state, profile, token));
}

void Controller::SaveTours(Node& node, std::map<std::string, Tour> updated)
{
	node.tours.swap(updated);
	try
	{
		Save();
	}
	catch (...)
	{
		node.tours.swap(updated);
		throw SaveFault("ter:ConfigurationConflict", "The preset tour could not be saved");
	}
}

std::string Controller::CreateTour(const std::string& node, const std::string& profile)
{
	Tour tour;
	tour.profile = profile;
	return CreateTour(node, std::move(tour));
}

std::string Controller::CreateTour(const std::string& node, Tour tour)
{
	std::lock_guard lock(mutex_);
	auto& state = nodes_.at(node);
	const auto route = routes_.find(tour.profile);
	Require(route != routes_.end() && route->second.node == node);
	if (state.tours.size() >= static_cast<std::size_t>(state.maxTours))
		throw ControlFault("ter:TooManyPresetTours", "The node has reached its preset tour capacity");
	tour.token = boost::uuids::to_string(boost::uuids::random_generator()());
	ValidateTour(state, tour);
	CommitTour(state, tour, true);
	return tour.token;
}

std::string Controller::Version(const Tour& tour)
{
	return DefinitionVersion(WriteTourState(tour));
}

Move Controller::ResolveSpot(const Node& node, const Tour& tour, const TourSpot& spot) const
{
	const auto route = routes_.find(tour.profile);
	Require(route != routes_.end());
	Move move{Motion::Absolute, spot.position, route->second.speed, route->second.limits};
	if (spot.home || spot.preset)
	{
		auto target = node.home;
		if (spot.preset)
		{
			const auto found = node.presets.find(*spot.preset);
			Require(found != node.presets.end(), "A tour spot references an unavailable preset");
			target = found->second.position;
		}
		Require(target.has_value(), "The node has no home position for this tour spot");
		for (std::size_t i = 0; i < target->size(); ++i)
			move.values[i] = (*target)[i];
	}
	for (std::size_t i = 0; i < move.values.size(); ++i)
	{
		Require(!move.values[i] || move.limits[i].Contains(*move.values[i]), "A tour spot exceeds the profile position limits");
		move.speed[i] = spot.speed[i].value_or(move.speed[i]);
		Require(Range{0, 1}.Contains(move.speed[i]));
	}
	return move;
}

void Controller::ValidateTour(const Node& node, const Tour& tour) const
{
	Require(!tour.token.empty() && tour.token.size() <= 64 && !tour.profile.empty());
	if (tour.spots.size() > MaxTourSpots)
		throw ControlFault("ter:TooManyPresets", "The tour has too many spots");
	Require(!tour.repeats || Range{1, MaxTourRepeats}.Contains(*tour.repeats));
	Require(!tour.duration || Range{0.001, MaxTourDuration}.Contains(*tour.duration));
	Require(!tour.automatic || !tour.spots.empty());
	for (const auto& spot : tour.spots)
	{
		const auto position = std::ranges::any_of(spot.position, [](const auto& axis) { return axis.has_value(); });
		Require(int(spot.home) + int(spot.preset.has_value()) + int(position) == 1,
						"Choose one preset, home, or explicit position for each tour spot");
		Require(bool(spot.position[0]) == bool(spot.position[1]), "Enter both pan and tilt for the spot position");
		Require(!spot.stay || Range{0, MaxSpotStay}.Contains(*spot.stay));
		ResolveSpot(node, tour, spot);
	}
}

void Controller::ModifyTour(const std::string& node, Tour tour, std::string_view expected)
{
	std::lock_guard lock(mutex_);
	auto& state = nodes_.at(node);
	if (!expected.empty())
	{
		const auto previous = state.tours.find(tour.token);
		if (previous == state.tours.end() || previous->second.profile != tour.profile ||
				Version(previous->second) != expected)
			throw DefinitionConflict();
	}
	FindTour(state, tour.profile, tour.token);
	ValidateTour(state, tour);
	CommitTour(state, tour, false);
}

void Controller::CommitTour(Node& state, const Tour& tour, bool creating)
{
	const auto oldTours = state.tours;
	auto next = oldTours;
	if (tour.automatic)
		for (auto& [_, other] : next)
			other.automatic = false;
	next[tour.token] = tour;
	SaveTours(state, std::move(next));
	if (creating)
		TourEvent(state, tour, "Initialized", false);
	// Empty SOAP creations do not affect the node's execution.
	if (creating && !tour.automatic)
		return;
	const auto now = now_();
	Update(state, now);
	if (state.execution && state.execution->token == tour.token)
		EndTour(state, true);
	else if (!creating)
		TourEvent(state, tour, "Changed", false);
	for (const auto& [key, other] : oldTours)
		if (key != tour.token && other.automatic != state.tours.at(key).automatic)
			TourEvent(state, state.tours.at(key), "Changed", false);
	AutoStart(state, now);
}

void Controller::RemoveTour(const std::string& node, const std::string& profile, const std::string& token,
														std::string_view expected)
{
	std::lock_guard lock(mutex_);
	auto& state = nodes_.at(node);
	if (!expected.empty())
	{
		const auto previous = state.tours.find(token);
		if (previous == state.tours.end() || previous->second.profile != profile || Version(previous->second) != expected)
			throw DefinitionConflict();
	}
	const auto previous = FindTour(state, profile, token);
	const auto deleted = TourMessage(state, previous, "Deleted", false);
	auto next = state.tours;
	next.erase(token);
	SaveTours(state, std::move(next));
	if (state.execution && state.execution->token == token)
	{
		Update(state, now_());
		EndTour(state, true);
	}
	Emit(deleted);
}

void Controller::BeginTour(Node& node, const Tour& tour, Time now)
{
	Execution execution{tour.token, tour.backward ? tour.spots.size() - 1 : 0, 0, false, {}, now, {}};
	for (const auto& spot : tour.spots)
	{
		const auto move = ResolveSpot(node, tour, spot);
		for (std::size_t i = 0; i < execution.axes.size(); ++i)
			execution.axes[i] |= move.values[i].has_value();
	}
	if (node.execution)
		StopTourAxes(node);
	node.execution = execution;
	BeginSpot(node, now);
}

bool Controller::TourOverlaps(const Node& node, const std::array<bool, 3>& axes) const
{
	if (!node.execution)
		return false;
	for (std::size_t i = 0; i < axes.size(); ++i)
		if (axes[i] && node.execution->axes[i])
			return true;
	return false;
}

void Controller::StopTourAxes(Node& node)
{
	for (std::size_t i = 0; i < node.axes.size(); ++i)
		if (node.execution->axes[i])
		{
			settled_ |= node.axes[i].velocity != 0;
			node.axes[i] = {};
		}
	CancelRecall(node);
	ReportMovement(node);
}

void Controller::BeginSpot(Node& node, Time now)
{
	auto& execution = *node.execution;
	const auto& tour = node.tours.at(execution.token);
	const auto& spot = tour.spots[execution.spot];
	try
	{
		auto move = ResolveSpot(node, tour, spot);
		CancelRecall(node);
		if (spot.preset)
		{
			const auto& preset = node.presets.at(*spot.preset);
			node.recalling = RecallContext{*spot.preset, preset.name, routes_.at(tour.profile), preset.position};
			PresetEvent(*node.recalling, "Invoked");
		}
		Apply(node, move, now);
		ReportRecall(node);
		ReportMovement(node);
	}
	catch (const ControlFault&)
	{
		EndTour(node, true);
	}
}

void Controller::EndTour(Node& node, bool stopMotion)
{
	if (!node.execution)
		return;
	const auto token = node.execution->token;
	if (stopMotion)
		StopTourAxes(node);
	node.execution.reset();
	if (const auto tour = node.tours.find(token); tour != node.tours.end())
		TourEvent(node, tour->second, "Changed", true);
}

void Controller::AutoStart(Node& node, Time now)
{
	if (node.execution || Moving(node))
		return;
	for (const auto& [token, tour] : node.tours)
		if (tour.automatic && !tour.spots.empty())
		{
			BeginTour(node, tour, now);
			if (node.execution)
				TourEvent(node, tour, "Changed", true);
			return;
		}
}

void Controller::AdvanceTour(Node& node, Time now)
{
	if (!node.execution || node.execution->paused)
		return;
	auto& execution = *node.execution;
	const auto& tour = node.tours.at(execution.token);
	if (tour.duration && Elapsed(execution.started, now) >= *tour.duration)
	{
		EndTour(node, true);
		return;
	}
	for (std::size_t i = 0; i < node.axes.size(); ++i)
		if (execution.axes[i] && node.axes[i].velocity != 0)
			return;
	if (!execution.dwell)
		execution.dwell = now;
	if (Elapsed(*execution.dwell, now) < tour.spots[execution.spot].stay.value_or(1))
		return;
	const auto last = tour.backward ? execution.spot == 0 : execution.spot + 1 == tour.spots.size();
	if (last && tour.repeats && ++execution.repeats >= *tour.repeats)
	{
		EndTour(node, false);
		return;
	}
	execution.spot =
			tour.backward ? (last ? tour.spots.size() - 1 : execution.spot - 1) : (last ? 0 : execution.spot + 1);
	execution.dwell.reset();
	BeginSpot(node, now);
	if (node.execution)
		TourEvent(node, tour, "Changed", false);
}

void Controller::OperateTour(const std::string& node, const std::string& profile, const std::string& token,
														 std::string_view operation, bool resumeOnly)
{
	std::lock_guard lock(mutex_);
	auto& state = nodes_.at(node);
	const auto tour = FindTour(state, profile, token);
	const auto now = now_();
	Update(state, now);
	AdvanceTour(state, now);
	const bool active = state.execution && state.execution->token == token;
	const bool resume = active && state.execution->paused;
	if (resumeOnly && !resume)
		throw ControlFault("ter:ActivationFailed", "The selected tour is not paused", true);
	if (operation == "Start")
	{
		Require(!tour.spots.empty());
		if (!active && (state.execution || Moving(state)))
			throw ControlFault("ter:ActivationFailed", "PTZ motion or another tour is active", true);
		ValidateTour(state, tour);
	}
	else if (operation != "Pause" && operation != "Stop")
		Require(false);
	if (tour.automatic && (operation == "Stop" || (operation == "Start" && !resume)))
	{
		auto next = state.tours;
		next.at(token).automatic = false;
		SaveTours(state, std::move(next));
		TourEvent(state, state.tours.at(token), "Changed", false);
	}
	if (operation == "Stop")
	{
		if (active)
			EndTour(state, true);
	}
	else if (operation == "Pause")
	{
		if (active && !resume)
		{
			state.execution->pausedAt = now;
			state.execution->paused = true;
			StopTourAxes(state);
			TourEvent(state, state.tours.at(token), "Changed", true);
		}
	}
	else if (resume)
	{
		auto& execution = *state.execution;
		execution.started += now - execution.pausedAt;
		execution.paused = false;
		if (execution.dwell)
			*execution.dwell += now - execution.pausedAt;
		else
			BeginSpot(state, now);
		if (state.execution)
			TourEvent(state, state.tours.at(token), "Changed", true);
	}
	else
	{
		BeginTour(state, tour, now);
		if (state.execution)
			TourEvent(state, state.tours.at(token), "Changed", !active);
	}
	TryCheckpoint(now);
}

void Controller::CheckConfiguration(const std::string& token, const Limits& limits)
{
	std::lock_guard lock(mutex_);
	for (const auto& [_, node] : nodes_)
		for (const auto& [unused, tour] : node.tours)
		{
			if (routes_.at(tour.profile).configuration != token)
				continue;
			for (const auto& spot : tour.spots)
			{
				const auto move = ResolveSpot(node, tour, spot);
				for (std::size_t i = 0; i < limits.size(); ++i)
					if (move.values[i] && !limits[i].Contains(*move.values[i]))
						throw ControlFault("ter:ConfigurationConflict", "The proposed limits exclude a configured preset tour spot",
															 true, "ter:Action");
			}
		}
}

void Controller::Routes(std::map<std::string, Route> routes)
{
	std::lock_guard lock(mutex_);
	InstallRoutes(std::move(routes), nullptr);
}

void Controller::InstallRoutes(std::map<std::string, Route> routes, const Tree* initial)
{
	auto previous = std::move(routes_);
	routes_ = std::move(routes);
	if (initial)
		LoadInitialState(*initial);
	const auto now = now_();
	bool changed = false;
	for (auto& [token, node] : nodes_)
	{
		Update(node, now);
		node.source.clear();
		for (const auto& [_, route] : routes_)
			if (route.node == token && !route.source.empty())
			{
				node.source = route.source;
				break;
			}
		for (auto it = node.tours.begin(); it != node.tours.end();)
		{
			const auto route = routes_.find(it->second.profile);
			bool valid = route != routes_.end() && route->second.node == token &&
									 node.tours.size() <= static_cast<std::size_t>(node.maxTours);
			if (valid)
				try
				{
					ValidateTour(node, it->second);
				}
				catch (const ControlFault&)
				{
					valid = false;
				}
			if (valid)
			{
				++it;
				continue;
			}
			auto deleted = TourMessage(node, it->second, "Deleted", false);
			if (const auto old = previous.find(it->second.profile); old != previous.end())
				deleted.video_source = old->second.source;
			const auto wasActive = node.execution && node.execution->token == it->first;
			it = node.tours.erase(it);
			if (wasActive)
				EndTour(node, true);
			Emit(std::move(deleted));
			changed = true;
		}
		if (previous.empty())
			AutoStart(node, now);
	}
	if (changed)
	{
		dirty_ = true;
		settled_ = true;
		TryCheckpoint(now);
	}
}
} // namespace osrv::ptz
