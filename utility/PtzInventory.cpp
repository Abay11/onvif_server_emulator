#include "PtzInventory.h"
#include "ChannelTopology.h"
#include "MediaProfilesManager.h"

#include <algorithm>
#include <cmath>
#include <regex>
#include <set>
#include <stdexcept>

namespace osrv::ptz
{
const std::array<SpaceDefinition, 8> Spaces{{
		{"AbsolutePanTiltPositionSpace",
		 "DefaultAbsolutePantTiltPositionSpace",
		 "http://www.onvif.org/ver10/tptz/PanTiltSpaces/PositionGenericSpace",
		 {-1, 1},
		 true},
		{"AbsoluteZoomPositionSpace",
		 "DefaultAbsoluteZoomPositionSpace",
		 "http://www.onvif.org/ver10/tptz/ZoomSpaces/PositionGenericSpace",
		 {0, 1},
		 false},
		{"RelativePanTiltTranslationSpace",
		 "DefaultRelativePanTiltTranslationSpace",
		 "http://www.onvif.org/ver10/tptz/PanTiltSpaces/TranslationGenericSpace",
		 {-1, 1},
		 true},
		{"RelativeZoomTranslationSpace",
		 "DefaultRelativeZoomTranslationSpace",
		 "http://www.onvif.org/ver10/tptz/ZoomSpaces/TranslationGenericSpace",
		 {-1, 1},
		 false},
		{"ContinuousPanTiltVelocitySpace",
		 "DefaultContinuousPanTiltVelocitySpace",
		 "http://www.onvif.org/ver10/tptz/PanTiltSpaces/VelocityGenericSpace",
		 {-1, 1},
		 true},
		{"ContinuousZoomVelocitySpace",
		 "DefaultContinuousZoomVelocitySpace",
		 "http://www.onvif.org/ver10/tptz/ZoomSpaces/VelocityGenericSpace",
		 {-1, 1},
		 false},
		{"PanTiltSpeedSpace", nullptr, "http://www.onvif.org/ver10/tptz/PanTiltSpaces/GenericSpeedSpace", {0, 1}, false},
		{"ZoomSpeedSpace", nullptr, "http://www.onvif.org/ver10/tptz/ZoomSpaces/ZoomGenericSpeedSpace", {0, 1}, false},
}};

namespace
{
void Require(bool condition, const char* field)
{
	if (!condition)
		throw std::invalid_argument(std::string("Invalid PTZ ") + field);
}

void CheckRange(const Tree& tree, Range bounds)
{
	const auto range = ReadRange(tree);
	Require(bounds.Contains(range.min) && bounds.Contains(range.max), "range");
}

Tree GenericSpace(const SpaceDefinition& spec)
{
	Tree result;
	result.put("space", spec.name);
	result.put("URI", spec.uri);
	result.put("XRange.Min", spec.range.min);
	result.put("XRange.Max", spec.range.max);
	if (spec.twoDimensional)
		result.put_child("YRange", result.get_child("XRange"));
	return result;
}

void NormalizeNode(Tree& node)
{
	Require(!node.get<bool>("GeoMove"), "GeoMove");
	Require(!node.get<bool>("FixedHomePosition") || node.get<bool>("HomeSupported"), "FixedHomePosition");
	Require(node.get<int>("MaximumNumberOfPresets") >= 0, "MaximumNumberOfPresets");
	Require(node.get<int>("MaximumNumberOfPresetTours", 0) >= 0, "MaximumNumberOfPresetTours");
	if (const auto commands = node.get_child_optional("AuxiliaryCommands"))
	{
		std::set<std::string> seen;
		for (const auto& [key, command] : *commands)
		{
			const auto& value = command.data();
			const auto extra = std::ranges::any_of(AdditionalAccessories, [&](std::string_view accessory) {
				return value == "osrv:" + std::string(accessory) + "|On" || value == "osrv:" + std::string(accessory) + "|Off";
			});
			Require(key.empty() && seen.insert(value).second &&
									(extra || std::ranges::find(CoreAuxiliaryCommands, value) != CoreAuxiliaryCommands.end()),
							"auxiliary command");
		}
	}

	auto& configured = node.get_child("SupportedPTZSpaces");
	std::set<std::string> seen;
	for (const auto& [key, space] : configured)
	{
		const auto name = space.get<std::string>("space");
		const auto spec = std::ranges::find_if(Spaces, [&](const auto& entry) { return entry.name == name; });
		Require(key.empty() && spec != Spaces.end(), "space category");
		Require(space.get<std::string>("URI") == spec->uri && seen.insert(name).second, "space URI");
		CheckRange(space.get_child("XRange"), spec->range);
		Require(bool(space.get_child_optional("YRange")) == spec->twoDimensional, "space dimensions");
		if (spec->twoDimensional)
			CheckRange(space.get_child("YRange"), spec->range);
	}
	for (const auto& spec : Spaces)
		if (!seen.contains(spec.name))
			configured.push_back({"", GenericSpace(spec)});
}

void NormalizeLimits(Tree& config, const Tree& node, const char* field, Space category)
{
	const auto& space = NodeSpace(node, category);
	if (!config.get_child_optional(field))
	{
		auto range = space;
		range.erase("space");
		config.put_child(field, range);
	}
	const auto& range = config.get_child(field);
	Require(range.get<std::string>("URI") == Spaces[category].uri, "limit space");
	CheckRange(range.get_child("XRange"), ReadRange(space.get_child("XRange")));
	if (Spaces[category].twoDimensional)
		CheckRange(range.get_child("YRange"), ReadRange(space.get_child("YRange")));
	else
		Require(!range.get_child_optional("YRange"), "zoom limit dimensions");
}

void NormalizeSpeed(Tree& config, const Tree& node, const char* field, Space category)
{
	const auto range = ReadRange(NodeSpace(node, category).get_child("XRange"));
	auto defaults = config.get_child(field, {});
	const auto speed = std::clamp(0.5, range.min, range.max);
	const auto x = defaults.get_child_optional("x") ? defaults.get<double>("x") : speed;
	const auto uri = defaults.get<std::string>("space", Spaces[category].uri);
	Require(uri == Spaces[category].uri, "speed space");
	Require(range.Contains(x), "default speed");
	defaults.put("x", x);
	defaults.put("space", uri);
	if (category == SpeedPanTilt)
	{
		const auto y = defaults.get_child_optional("y") ? defaults.get<double>("y") : x;
		Require(range.Contains(y), "default tilt speed");
		defaults.put("y", y);
	}
	config.put_child(field, defaults);
}
} // namespace

bool Range::Contains(double value) const
{
	return std::isfinite(value) && value >= min && value <= max;
}

Range ReadRange(const Tree& tree)
{
	const Range range{tree.get<double>("Min"), tree.get<double>("Max")};
	Require(std::isfinite(range.min) && std::isfinite(range.max) && range.min <= range.max, "range");
	return range;
}

double Seconds(std::string_view duration)
{
	static const std::regex pattern(
			R"(^\s*P(?:([0-9]+)D)?(T(?:([0-9]+)H)?(?:([0-9]+)M)?(?:([0-9]+(?:\.[0-9]+)?)S)?)?\s*$)");
	Require(duration.size() <= 128, "duration");
	const std::string value(duration);
	std::smatch parts;
	Require(std::regex_match(value, parts, pattern) &&
							(parts[2].matched ? parts[3].matched || parts[4].matched || parts[5].matched : parts[1].matched),
					"duration");
	auto number = [&](int index) { return parts[index].matched ? std::stod(parts[index].str()) : 0.0; };
	const auto seconds = number(1) * 86400 + number(3) * 3600 + number(4) * 60 + number(5);
	Require(std::isfinite(seconds), "duration");
	return seconds;
}

const Tree& NodeSpace(const Tree& node, Space category)
{
	const auto& list = node.get_child("SupportedPTZSpaces");
	const auto found = std::ranges::find_if(
			list, [&](const auto& item) { return item.second.template get<std::string>("space") == Spaces[category].name; });
	Require(found != list.end(), "node space");
	return found->second;
}

const Tree& ByToken(const Tree& list, std::string_view token)
{
	const auto found = std::ranges::find_if(
			list, [&](const auto& item) { return item.second.template get<std::string>("token") == token; });
	if (found == list.end())
		throw std::invalid_argument("Unknown PTZ token: " + std::string(token));
	return found->second;
}

void NormalizeConfiguration(Tree& config, const Tree& node, const Tree& options)
{
	for (const auto& spec : Spaces)
		if (spec.defaultField)
		{
			const auto uri = config.get<std::string>(spec.defaultField, spec.uri);
			Require(uri == spec.uri, "default space");
			config.put(spec.defaultField, uri);
		}
	NormalizeSpeed(config, node, "DefaultPTZSpeed.PanTilt", SpeedPanTilt);
	NormalizeSpeed(config, node, "DefaultPTZSpeed.Zoom", SpeedZoom);
	NormalizeLimits(config, node, "PanTiltLimits.Range", AbsolutePanTilt);
	NormalizeLimits(config, node, "ZoomLimits.Range", AbsoluteZoom);

	const Range timeout{Seconds(options.get<std::string>("PTZTimeout.Min")),
											Seconds(options.get<std::string>("PTZTimeout.Max"))};
	Require(timeout.Contains(Seconds(config.get<std::string>("DefaultPTZTimeout"))), "default timeout");
}

void NormalizeNodes(Tree& nodes, const Tree& catalog, bool useChannelTemplates)
{
	std::set<std::string> configuredTokens;
	for (auto& [_, node] : nodes)
	{
		const auto token = node.get<std::string>("token");
		Require(!token.empty() && configuredTokens.insert(token).second, "node token");
		NormalizeNode(node);
	}

	const Tree empty;
	const auto& options = catalog.get_child("PTZConfigurationOptions", empty);
	const auto& configs = catalog.get_child("PTZ", empty);
	std::set<std::string> configTokens, optionTokens, nodeTokens;
	Tree active;
	for (const auto& [_, config] : configs)
	{
		const auto token = config.get<std::string>("token");
		const auto nodeToken = config.get<std::string>("NodeToken");
		Require(!token.empty() && configTokens.insert(token).second, "configuration token");
		Require(!nodeToken.empty(), "node token");
		const auto* node = &nodes;
		if (configuredTokens.contains(nodeToken))
			node = &ByToken(nodes, nodeToken);
		else
		{
			Require(useChannelTemplates && !nodes.empty(), "node reference");
			node = &nodes.front().second;
		}
		auto copy = config;
		NormalizeConfiguration(copy, *node, ByToken(options, token));
		if (nodeTokens.insert(nodeToken).second)
		{
			auto activeNode = *node;
			activeNode.put("token", nodeToken);
			active.push_back({"", activeNode});
		}
	}
	for (const auto& [_, option] : options)
	{
		const auto token = option.get<std::string>("token");
		Require(configTokens.contains(token) && optionTokens.insert(token).second, "configuration options token");
	}
	nodes.swap(active);
}

Limits ConfigurationLimits(const Tree& config)
{
	return {ReadRange(config.get_child("PanTiltLimits.Range.XRange")),
					ReadRange(config.get_child("PanTiltLimits.Range.YRange")),
					ReadRange(config.get_child("ZoomLimits.Range.XRange"))};
}

Coordinates ConfigurationSpeed(const Tree& config)
{
	return {config.get<double>("DefaultPTZSpeed.PanTilt.x"), config.get<double>("DefaultPTZSpeed.PanTilt.y"),
					config.get<double>("DefaultPTZSpeed.Zoom.x")};
}

std::optional<ProfileRoute> ResolveProfile(const utility::media::MediaProfilesManager& manager, const Tree& nodes,
																					const Tree& profile)
{
	const auto token = profile.get<std::string>("PTZ", "");
	if (token.empty() || !manager.Compatible(profile, "PTZ", token))
		return {};
	auto config = manager.GetConfigByToken(token, "PTZ");
	const auto node = config.get<std::string>("NodeToken");
	const auto& catalog = manager.ReaderWriter()->ConfigsTree();
	const auto& options = ByToken(catalog.get_child("PTZConfigurationOptions"), token);
	NormalizeConfiguration(config, ByToken(nodes, node), options);
	const auto video = profile.get<std::string>("VideoSource", "");
	const auto source =
			video.empty() ? std::string{} : manager.GetConfigByToken(video, "VideoSource").get<std::string>("SourceToken");
	const auto* topology = manager.Topology();
	const auto channel = topology ? std::string(topology->Owner("PTZNodes", node)) : source;
	if (topology && (channel.empty() || channel != topology->Owner("PTZ", token)))
		return {};
	return ProfileRoute{{node, token, source, ConfigurationLimits(config), ConfigurationSpeed(config)},
											channel, std::move(config),
											{Seconds(options.get<std::string>("PTZTimeout.Min")),
											 Seconds(options.get<std::string>("PTZTimeout.Max"))}};
}
} // namespace osrv::ptz
