#pragma once

#include "../utility/EventService.h"
#include "../utility/ItemFilter.h"

#include <memory>
#include <optional>

class ILogger;

namespace osrv::event
{
class EventSource;

struct PushReference
{
	std::string path;
	std::string current_time;
	std::string termination_time;
};

class BasicNotification
{
public:
	BasicNotification(std::shared_ptr<EventSource> source, const ILogger& logger,
			const boost::property_tree::ptree& config, std::map<std::string, std::string> namespaces);
	~BasicNotification();

	PushReference Subscribe(const std::string& address, boost::property_tree::ptree referenceParameters,
			const std::optional<std::string>& termination, TopicPredicate topic, ContentPredicate content);
	PushReference Renew(const std::string& path, const std::optional<std::string>& termination);
	void Synchronize(const std::string& path);
	void Unsubscribe(const std::string& path);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};
}
