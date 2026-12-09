#pragma once

#include "../HttpServerFwd.h"
#include "../utility/EventService.h"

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

namespace event
{
class IEventGenerator;
class EventSource;

inline constexpr std::chrono::seconds MaxPullMessagesTimeout{60};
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

struct EventGeneratorRegistration
{
	EventGeneratorFactory create;
	EventTopicDescription description;
};

TopicPredicate ParsePullPointTopicFilter(const boost::property_tree::ptree& request,
		const std::map<std::string, std::string>& topic_namespaces, const std::vector<std::string>& supported_topics);

void init_service(HttpServer& /*srv*/, const osrv::ServerConfigs& /*configs*/, const std::string& /*configs_path*/,
									ILogger& /*logger*/, const std::shared_ptr<EventSource>& source,
									const std::vector<EventGeneratorRegistration>& generators,
									const utility::media::ChannelTopology& topology);
void stop_service();
} // namespace event
} // namespace osrv
