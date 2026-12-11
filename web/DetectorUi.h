#pragma once
#include <boost/property_tree/ptree.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
namespace utility
{
class AnalyticsRules;
}
namespace osrv
{
class IOnvifServer;
struct ServerConfigs;
class DetectorUi
{
public:
	explicit DetectorUi(IOnvifServer& server);
	std::string Read() const;
	void Change(const boost::property_tree::ptree& command, std::string_view request);

private:
	std::string EventRevision() const;
	void ChangeCustom(const boost::property_tree::ptree& command, std::string_view request);
	void SaveEventSettings(std::string bytes,
			const std::function<void(boost::property_tree::ptree&, const std::function<void()>&)>& commit);

	mutable std::mutex mutex_;
	std::string events_path_;
	std::shared_ptr<utility::AnalyticsRules> rules_;
	std::shared_ptr<ServerConfigs> configs_;
	std::string events_bytes_;
	boost::property_tree::ptree events_;
	std::uint64_t event_revision_ = 0;
	std::vector<std::string> channel_sources_;
};
} // namespace osrv
