#pragma once

#include "../HttpServerFwd.h"
#include "../utility/CustomDetector.h"

#include <boost/asio/io_context.hpp>
#include <boost/property_tree/ptree_fwd.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ILogger;
namespace utility::media { class ChannelTopology; }

namespace osrv
{
struct ServerConfigs;
namespace device_io { class Controller; }

namespace event
{
class IEventGenerator;
class EventSource;

inline constexpr std::size_t MaxPullPoints = 32;
boost::property_tree::ptree EventCapabilities();

inline constexpr std::chrono::seconds MaxPullMessagesTimeout{60};
std::chrono::nanoseconds ParseFixedDuration(std::string_view duration, std::chrono::seconds maximum);
std::chrono::nanoseconds ParsePullMessagesTimeout(std::string_view duration);

// Factories run before the notification loop starts. Generators retain their own dependencies.
using EventGeneratorFactory = std::function<std::shared_ptr<IEventGenerator>(const boost::property_tree::ptree&,
																																						 boost::asio::io_context&, const ILogger&)>;

struct EventTopicDescription
{
	std::string topic;
	std::vector<std::pair<std::string, std::string>> source_properties;
	std::vector<std::pair<std::string, std::string>> data_properties;
	bool is_property = true;
	std::vector<std::pair<std::string, std::string>> data_elements;
};

inline constexpr auto DigitalInputTopic = "tns1:Device/Trigger/DigitalInput";
inline constexpr auto RelayTopic = "tns1:Device/Trigger/Relay";
std::vector<EventTopicDescription> DeviceIoTopics();
void ConnectDeviceIoEvents(const std::shared_ptr<device_io::Controller>& controller,
		const std::shared_ptr<EventSource>& source);

struct EventGeneratorRegistration
{
	EventGeneratorFactory create;
	EventTopicDescription description;
};

TopicPredicate ParsePullPointTopicFilter(const boost::property_tree::ptree& request,
		const std::map<std::string, std::string>& topic_namespaces, const std::vector<std::string>& supported_topics);

CustomDetectorCatalog PrepareCustomDetectors(const boost::property_tree::ptree& config);
boost::property_tree::ptree CustomTopicChoices(const CustomDetectorCatalog& catalog);
std::map<std::string, std::string> CustomTopicAliases();
const std::string& CustomDetectorTopicPrefix();

void init_service(HttpServer& /*srv*/, const osrv::ServerConfigs& /*configs*/, const std::string& /*configs_path*/,
									ILogger& /*logger*/, const std::shared_ptr<EventSource>& source,
									const std::vector<EventGeneratorRegistration>& generators,
									const utility::media::ChannelTopology& topology);
void stop_service();
} // namespace event
} // namespace osrv
