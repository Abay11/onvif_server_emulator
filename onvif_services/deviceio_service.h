#pragma once

#include "IOnvifService.h"

namespace osrv
{
boost::property_tree::ptree DeviceIOCapabilities(IOnvifServer& server);
HandlerSP MakeDeviceIoHandler(const std::map<std::string, std::string>& namespaces,
		const std::shared_ptr<boost::property_tree::ptree>& configs,
		const std::shared_ptr<IOnvifServer>& server, const std::string& operation, bool deviceIo);

class DeviceIOService : public IOnvifService
{
public:
	DeviceIOService(const std::string& service_uri, const std::string& service_name, std::shared_ptr<IOnvifServer> srv);
};
} // namespace osrv
