#pragma once

#include "IOnvifService.h"

#include <string_view>

namespace osrv
{
inline constexpr std::size_t MaximumReceiverUriLength = 2048;

pt::ptree ReceiverCapabilities();
std::string ReceiverPublicUri(std::string_view uri);
std::string ReceiverGstreamerUri(std::string_view uri, std::string_view transport);

class ReceiverService : public IOnvifService
{
public:
	ReceiverService(const std::string& uri, const std::string& name, std::shared_ptr<IOnvifServer> server);
};
} // namespace osrv
