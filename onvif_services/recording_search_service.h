#pragma once

#include "IOnvifService.h"

namespace osrv
{
inline constexpr auto RecordingSearchNamespace = "http://www.onvif.org/ver10/search/wsdl";
boost::property_tree::ptree RecordingSearchCapabilities();

class RecordingSearchService : public IOnvifService
{
public:
	RecordingSearchService(const std::string& service_uri, const std::string& service_name,
												 std::shared_ptr<IOnvifServer> srv);

};
} // namespace osrv
