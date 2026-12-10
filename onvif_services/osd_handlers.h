#pragma once

#include <boost/property_tree/ptree_fwd.hpp>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace osrv
{
struct OnvifRequestBase;
class IOnvifServer;

void AddOsdHandlers(std::vector<std::shared_ptr<OnvifRequestBase>>& handlers,
										const std::map<std::string, std::string>& namespaces,
										const std::shared_ptr<boost::property_tree::ptree>& configs, IOnvifServer& server);
} // namespace osrv
