#pragma once

#include "IOnvifService.h"

namespace osrv
{
boost::property_tree::ptree DeviceIOCapabilities(IOnvifServer& server);

class DeviceIOService : public IOnvifService
{
public:
	DeviceIOService(const std::string& service_uri, const std::string& service_name, std::shared_ptr<IOnvifServer> srv);
};
} // namespace osrv
