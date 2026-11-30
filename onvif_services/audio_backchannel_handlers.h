#pragma once

#include <boost/property_tree/ptree.hpp>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace utility::media
{
class MediaProfilesManager;
}
namespace osrv
{
class OnvifRequestBase;
void AddAudioBackchannelHandlers(std::vector<std::shared_ptr<OnvifRequestBase>>& handlers,
																 const std::map<std::string, std::string>& namespaces,
																 const std::shared_ptr<boost::property_tree::ptree>& serviceConfig,
																 const utility::media::MediaProfilesManager& manager, bool media2);
boost::property_tree::ptree AudioBackchannelConfigurationXml(const utility::media::MediaProfilesManager& manager,
																														 std::string_view type,
																														 const boost::property_tree::ptree& config);
} // namespace osrv
