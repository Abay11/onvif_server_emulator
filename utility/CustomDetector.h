#pragma once

#include <boost/property_tree/ptree.hpp>

#include <cstdint>
#include <random>
#include <variant>

#include "../onvif/Notification.h"
#include "EventService.h"

namespace utility::media
{
class ChannelTopology;
}

namespace osrv::event
{
inline constexpr char CustomTopicNamespace[] = "urn:onvif-server-emulator:custom-events";
inline constexpr char CustomTopicPrefix[] = "custom";

using DetectorValue = std::variant<std::int32_t, double, bool, std::string>;

struct CustomSourceField
{
	std::string name, kind, value, videoSource, configuration;
	const char* XsdType() const;
};

struct CustomDataField
{
	std::string name;
	// Fixed values and allowed sets share a discrete representation.
	std::vector<DetectorValue> values;
	std::pair<DetectorValue, DetectorValue> bounds;
	const char* XsdType() const;
	std::string Sample(std::mt19937& random) const;
};

struct CustomDetector
{
	std::string id, topic;
	TopicPath path;
	bool enabled, automatic;
	int interval;
	std::vector<CustomSourceField> source;
	std::vector<CustomDataField> data;
};

struct CustomSourceChoice
{
	CustomSourceField binding;
	std::string label;
};

using CustomDetectorCatalog = std::vector<CustomDetector>;
using ChannelSources = std::map<std::string, std::pair<std::string, std::string>>;

ChannelSources CustomChannelSources(const utility::media::ChannelTopology& topology);
std::vector<CustomSourceChoice> CustomSourceChoices(const ChannelSources& channels,
																										const boost::property_tree::ptree& analytics);
CustomDetector ReadCustomDetector(const boost::property_tree::ptree& definition, const std::string& path,
																	const std::string& prefix = CustomTopicPrefix);
NotificationMessage ResolveCustomSources(const CustomDetector& detector, const std::vector<CustomSourceChoice>& choices,
																				 const std::string& path, bool allowMissing = false);

[[noreturn]] void CustomDetectorError(const std::string& path, const std::string& message);
} // namespace osrv::event
