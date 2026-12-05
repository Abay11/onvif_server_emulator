#pragma once

#include "IOnvifService.h"

class ILogger;

namespace osrv
{
boost::property_tree::ptree ReplayCapabilities();

class ReplayControlService : public IOnvifService
{
public:
	ReplayControlService(const std::string& service_uri, const std::string& service_name,
											 std::shared_ptr<IOnvifServer> srv);
};
} // namespace osrv
