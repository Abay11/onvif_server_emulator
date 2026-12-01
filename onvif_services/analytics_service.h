#pragma once

#include "IOnvifService.h"

#include "../HttpServerFwd.h"

#include <boost/property_tree/ptree_fwd.hpp>

#include <string>

class ILogger;

namespace utility
{
class AnalyticsRules;
}

namespace utility::media
{
class MediaProfilesManager;
}

namespace osrv
{

namespace analytics
{

void fillConfiguration(const boost::property_tree::ptree& json, boost::property_tree::ptree& xml,
											 const utility::media::MediaProfilesManager& manager);

void fillConfiguration(const boost::property_tree::ptree& json, boost::property_tree::ptree& xml,
											 const boost::property_tree::ptree& profiles);

void fillInstalledModules(const boost::property_tree::ptree& configuration, boost::property_tree::ptree& out,
													std::string_view element);
boost::property_tree::ptree supportedModules(const boost::property_tree::ptree& configuration);
boost::property_tree::ptree executeModuleRequest(const std::string& operation, const std::string& xml,
																								 utility::media::MediaProfilesManager& manager,
																								 utility::AnalyticsRules& rules);
boost::property_tree::ptree serviceCapabilities(const boost::property_tree::ptree& configured);
inline constexpr bool ModuleSupport = true;

} // namespace analytics

class AnalyticsService : public IOnvifService
{
public:
	AnalyticsService(const std::string& service_uri, const std::string& service_name, std::shared_ptr<IOnvifServer> srv);
};

} // namespace osrv
