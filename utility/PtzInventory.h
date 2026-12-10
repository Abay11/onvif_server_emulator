#pragma once

#include <boost/property_tree/ptree.hpp>

#include <array>
#include <string_view>

namespace osrv::ptz
{
using Tree = boost::property_tree::ptree;

struct Range
{
	double min;
	double max;
	bool Contains(double value) const;
};

struct SpaceDefinition
{
	const char* name;
	const char* defaultField;
	const char* uri;
	Range range;
	bool twoDimensional;
};

// In ONVIF types XSD order, also used to index the space categories.
enum Space
{
	AbsolutePanTilt,
	AbsoluteZoom,
	RelativePanTilt,
	RelativeZoom,
	VelocityPanTilt,
	VelocityZoom,
	SpeedPanTilt,
	SpeedZoom
};

extern const std::array<SpaceDefinition, 8> Spaces;
inline constexpr std::array CoreAuxiliaryCommands{"tt:Wiper|On",	 "tt:Wiper|Off",					 "tt:Washer|On",
																									"tt:Washer|Off", "tt:WashingProcedure|On", "tt:WashingProcedure|Off",
																									"tt:IRLamp|On",	 "tt:IRLamp|Off",					 "tt:IRLamp|Auto"};
inline constexpr std::array AdditionalAccessories{"Heater", "Fan", "VisibleIlluminator", "Defogger"};

double Seconds(std::string_view duration);
Range ReadRange(const Tree& tree);
const Tree& NodeSpace(const Tree& node, Space category);
const Tree& ByToken(const Tree& list, std::string_view token);
void NormalizeNodes(Tree& nodes, const Tree& catalog, bool useChannelTemplates);
void NormalizeConfiguration(Tree& config, const Tree& node, const Tree& options);
} // namespace osrv::ptz
