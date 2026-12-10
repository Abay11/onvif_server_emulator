#include "PtzUi.h"

#include "../utility/ChannelTopology.h"
#include "../utility/MediaProfilesManager.h"

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <boost/property_tree/json_parser.hpp>
#include <format>
#include <glib.h>

namespace osrv::web
{
namespace
{
using namespace ptz;

std::string Encode(const Tree& tree)
{
	std::ostringstream encoded;
	boost::property_tree::write_json(encoded, tree, false);
	return encoded.str();
}

void AppendField(std::string& object, std::string_view key, const std::string& json)
{
	object.resize(object.rfind('}'));
	if (object.back() != '{')
		object += ',';
	object += std::format("\"{}\":{}}}", key, json);
}

void AppendItem(std::string& array, const std::string& json)
{
	if (array.size() > 1)
		array += ',';
	array += json;
}

bool ValidText(const std::string& value, std::size_t limit)
{
	if (!g_utf8_validate(value.data(), value.size(), nullptr) ||
			static_cast<std::size_t>(g_utf8_strlen(value.data(), value.size())) > limit)
		return false;
	for (auto* cursor = value.c_str(); *cursor; cursor = g_utf8_next_char(cursor))
	{
		const auto code = g_utf8_get_char(cursor);
		if ((code < 0x20 && code != '\t' && code != '\n' && code != '\r') || code == 0xfffe || code == 0xffff)
			return false;
	}
	return true;
}

std::string Field(const Tree& command, const char* key, std::size_t limit = 64, bool allowEmpty = false)
{
	const auto field = command.get_child_optional(key);
	if (command.count(key) != 1 || !field || !field->empty() || !ValidText(field->data(), limit) ||
			(!allowEmpty && field->data().empty()))
		throw PtzFieldError(key, "Enter a valid value for this field");
	return field->data();
}

template <typename T>
std::optional<T> OptionalNumber(const Tree& input, const char* key)
{
	if (!input.count(key))
		return {};
	Field(input, key);
	const auto value = input.get_optional<T>(key);
	if (!value || !std::isfinite(static_cast<double>(*value)))
		throw PtzFieldError(key, "Enter a finite number");
	return *value;
}

void PutAxes(Tree& tree, const auto& axes)
{
	constexpr std::array keys{"pan", "tilt", "zoom"};
	for (std::size_t i = 0; i < keys.size(); ++i)
	{
		if constexpr (std::is_same_v<std::remove_cvref_t<decltype(axes[i])>, double>)
			tree.put(keys[i], axes[i]);
		else if (axes[i])
			tree.put(keys[i], *axes[i]);
	}
}

AxisValues ReadAxes(const Tree& input, const Limits& limits, const char* field)
{
	AxisValues result{OptionalNumber<double>(input, "pan"), OptionalNumber<double>(input, "tilt"),
										OptionalNumber<double>(input, "zoom")};
	for (std::size_t i = 0; i < result.size(); ++i)
		if (result[i] && !limits[i].Contains(*result[i]))
			throw PtzFieldError(field, "The spot coordinates or speed are outside the allowed range");
	return result;
}

Limits SpeedLimits(const Tree& node)
{
	const auto panTilt = ReadRange(NodeSpace(node, SpeedPanTilt).get_child("XRange"));
	return {panTilt, panTilt, ReadRange(NodeSpace(node, SpeedZoom).get_child("XRange"))};
}

bool Flag(const Tree& input, const char* field)
{
	const auto flag = Field(input, field);
	if (flag != "true" && flag != "false")
		throw PtzFieldError(field, "Select a valid option");
	return flag == "true";
}

Tour Draft(const Tree& input, const ProfileRoute& selected, const Tree& node, const std::string& profile)
{
	Tour tour;
	tour.profile = profile;
	tour.name = Field(input, "name", 64, true);
	tour.automatic = Flag(input, "automatic");
	tour.backward = Flag(input, "backward");
	tour.repeats = OptionalNumber<int>(input, "repeats");
	tour.duration = OptionalNumber<double>(input, "duration");
	const auto spots = input.get_child_optional("spots");
	if (!spots || !spots->data().empty() || spots->empty() || spots->size() > MaxTourSpots)
		throw PtzFieldError("spots", "Add between one and 64 tour spots");
	for (const auto& [key, value] : *spots)
	{
		if (!key.empty() || !value.data().empty())
			throw PtzFieldError("spots", "Each spot must be a JSON object in the ordered spots array");
		const auto target = Field(value, "target");
		TourSpot spot;
		if (target == "preset")
			spot.preset = Field(value, "preset");
		else if (target == "home")
			spot.home = true;
		else if (target == "position")
			spot.position = ReadAxes(value.get_child("position"), selected.route.limits, "position");
		else
			throw PtzFieldError("target", "Select a preset, home, or explicit position");
		if (const auto speed = value.get_child_optional("speed"))
			spot.speed = ReadAxes(*speed, SpeedLimits(node), "speed");
		spot.stay = OptionalNumber<double>(value, "stay");
		tour.spots.push_back(std::move(spot));
	}
	return tour;
}

std::string TourJson(const Tour& tour)
{
	Tree item;
	item.put("token", tour.token);
	item.put("name", tour.name);
	item.put("automatic", tour.automatic);
	item.put("backward", tour.backward);
	item.put("version", Controller::Version(tour));
	if (tour.repeats)
		item.put("repeats", *tour.repeats);
	if (tour.duration)
		item.put("duration", *tour.duration);
	std::string spots = "[";
	for (const auto& spot : tour.spots)
	{
		Tree fields;
		fields.put("target", spot.preset ? "preset" : spot.home ? "home" : "position");
		if (spot.preset)
			fields.put("preset", *spot.preset);
		if (spot.stay)
			fields.put("stay", *spot.stay);
		Tree position, speed;
		PutAxes(position, spot.position);
		PutAxes(speed, spot.speed);
		if (!position.empty())
			fields.put_child("position", position);
		if (!speed.empty())
			fields.put_child("speed", speed);
		AppendItem(spots, Encode(fields));
	}
	auto json = Encode(item);
	AppendField(json, "spots", spots + "]");
	return json;
}

ProfileRoute Select(const utility::media::MediaProfilesManager& manager, const Tree& nodes,
										const std::string& channel, const std::string& profile)
{
	if (!channel.empty() && !profile.empty() && ValidText(channel, 64) && ValidText(profile, 64))
		try
		{
			if (auto route = ResolveProfile(manager, nodes, manager.GetProfileByToken(profile));
					route && route->channel == channel)
				return std::move(*route);
		}
		catch (const osrv::no_such_profile&)
		{
		}
	throw PtzFieldError("profile", "The selected profile is unavailable for this channel");
}

void PutLimits(Tree& tree, const Limits& limits)
{
	constexpr std::array keys{"pan", "tilt", "zoom"};
	for (std::size_t i = 0; i < keys.size(); ++i)
	{
		const auto axis = std::string(keys[i]);
		tree.put(axis + ".min", limits[i].min);
		tree.put(axis + ".max", limits[i].max);
	}
}

std::string View(const ProfileRoute& selected, const Tree& nodes, Controller& controller, const std::string& profile)
{
	const auto& token = selected.route.node;
	const auto& node = ByToken(nodes, token);
	const auto sample = controller.Read(token);
	Tree result, accessories;
	result.put("node", token);
	result.put("name", node.get<std::string>("Name", token));
	result.put("home", controller.HasHome(token));
	result.put("maxPresets", node.get<int>("MaximumNumberOfPresets"));
	result.put("maxTours", node.get<int>("MaximumNumberOfPresetTours", 0));
	auto& status = result.put_child("status", {});
	status.put("utc", std::format("{:%FT%T}Z", std::chrono::floor<std::chrono::milliseconds>(sample.utc)));
	PutAxes(status.put_child("position", {}), sample.position);
	status.put("panTiltMoving", sample.PanTiltMoving());
	status.put("zoomMoving", sample.ZoomMoving());
	status.put("washing", sample.washing);
	status.put("auxiliaryCommand", sample.auxiliaryCommand);
	if (!sample.recall.token.empty())
	{
		status.put("recall.token", sample.recall.token);
		status.put("recall.name", sample.recall.name);
		status.put("recall.profile", sample.recall.profile);
		status.put("recall.outcome", sample.recall.outcome);
		status.put("recall.sequence", sample.recall.sequence);
	}
	status.put("tour.phase", sample.tourPhase);
	if (sample.tourSpot)
	{
		status.put("tour.token", sample.tour);
		status.put("tour.profile", sample.tourProfile);
		status.put("tour.spot", *sample.tourSpot + 1);
	}
	for (const auto& [key, mode] : sample.accessories)
		accessories.push_back({key, Tree(mode)});
	if (!accessories.empty())
		status.put_child("accessories", accessories);
	PutLimits(result.put_child("limits", {}), selected.route.limits);
	PutLimits(result.put_child("speedLimits", {}), SpeedLimits(node));

	std::string presets = "[", tours = "[", commands = "[";
	for (const auto& [key, preset] : controller.Presets(token))
	{
		Tree item;
		item.put("token", key);
		item.put("name", preset.name);
		item.put("version", Controller::Version(preset));
		PutAxes(item.put_child("position", {}), preset.position);
		AppendItem(presets, Encode(item));
	}
	for (const auto& tour : controller.Tours(token, profile))
		AppendItem(tours, TourJson(tour.definition));
	const Tree empty;
	for (const auto& [_, command] : node.get_child("AuxiliaryCommands", empty))
	{
		Tree item;
		item.put("command", command.data());
		AppendItem(commands, Encode(item));
	}
	auto json = Encode(result);
	AppendField(json, "presets", presets + "]");
	AppendField(json, "tours", tours + "]");
	AppendField(json, "commands", commands + "]");
	return json;
}
} // namespace

std::string PtzCatalog(const utility::media::MediaProfilesManager& manager, const Tree& nodes)
{
	const auto lock = manager.Lock();
	struct Channel
	{
		std::string label;
		std::string profiles = "[";
	};
	std::map<std::string, Channel> channels;
	const auto& catalog = manager.ReaderWriter()->ConfigsTree();
	if (const auto* topology = manager.Topology())
	{
		for (const auto& [_, channel] : topology->Channels())
			channels.emplace(channel.get<std::string>("token"), Channel{channel.get<std::string>("name")});
	}
	else
	{
		const Tree empty;
		for (const auto& [_, source] : catalog.get_child("VideoSource", empty))
		{
			const auto token = source.get<std::string>("SourceToken");
			channels.try_emplace(token, Channel{source.get<std::string>("Name", token)});
		}
	}
	for (const auto& [_, profile] : catalog.get_child("MediaProfiles"))
		if (const auto route = ResolveProfile(manager, nodes, profile); route && channels.contains(route->channel))
		{
			Tree item;
			const auto token = profile.get<std::string>("token");
			item.put("token", token);
			item.put("name", profile.get<std::string>("Name", token));
			item.put("node", route->route.node);
			AppendItem(channels.at(route->channel).profiles, Encode(item));
		}

	std::string result = "[";
	for (const auto& [token, channel] : channels)
	{
		Tree item;
		item.put("token", token);
		item.put("name", channel.label);
		auto json = Encode(item);
		AppendField(json, "profiles", channel.profiles + "]");
		AppendItem(result, json);
	}
	return "{\"channels\":" + result + "]}";
}

std::string PtzStatus(const utility::media::MediaProfilesManager& manager, const Tree& nodes, Controller& controller,
											const std::string& channel, const std::string& profile)
{
	const auto lock = manager.Lock();
	return View(Select(manager, nodes, channel, profile), nodes, controller, profile);
}

std::string PtzCommand(const utility::media::MediaProfilesManager& manager, const Tree& nodes, Controller& controller,
								const Tree& command)
{
	const auto action = Field(command, "action");
	const auto channel = Field(command, "channel");
	const auto profile = Field(command, "profile");
	const auto lock = manager.Lock();
	const auto selected = Select(manager, nodes, channel, profile);
	const auto& route = selected.route;
	if (action == "capture-preset")
		controller.SetPreset(route.node, {}, Field(command, "name", 64, true));
	else if (action == "update-preset")
		controller.SetPreset(route.node, Field(command, "token"), Field(command, "name", 64, true), Field(command, "version"));
	else if (action == "remove-preset")
		controller.RemovePreset(route.node, Field(command, "token"), Field(command, "version"));
	else if (action == "recall-preset")
		controller.Recall(route.node, Field(command, "token"), {Motion::Absolute, {}, route.speed, route.limits}, profile);
	else if (action == "create-tour" || action == "update-tour")
	{
		auto tour = Draft(command, selected, ByToken(nodes, route.node), profile);
		if (action == "create-tour")
			controller.CreateTour(route.node, std::move(tour));
		else
		{
			tour.token = Field(command, "token");
			controller.ModifyTour(route.node, std::move(tour), Field(command, "version"));
		}
	}
	else if (action == "remove-tour")
		controller.RemoveTour(route.node, profile, Field(command, "token"), Field(command, "version"));
	else if (action == "operate-tour")
	{
		const auto operation = Field(command, "operation");
		if (operation != "Start" && operation != "Pause" && operation != "Resume" && operation != "Stop")
			throw PtzFieldError("operation", "Select a supported tour operation");
		controller.OperateTour(route.node, profile, Field(command, "token"), operation == "Resume" ? "Start" : operation,
													 operation == "Resume");
	}
	else if (action == "auxiliary")
		controller.Auxiliary(route.node, Field(command, "command", 128), profile);
	else
		throw PtzFieldError("action", "Select a supported PTZ action");
	return "{\"status\":\"accepted\",\"view\":" + View(selected, nodes, controller, profile) + "}";
}
} // namespace osrv::web
