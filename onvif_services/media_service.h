#pragma once

#include "IOnvifService.h"

#include "../HttpServerFwd.h"

#include <boost/property_tree/ptree_fwd.hpp>
#include <vector>

class ILogger;

namespace utility::media
{
class MediaProfilesManager;
}

namespace osrv
{
class MediaService : public IOnvifService
{
public:
	MediaService(const std::string& service_uri, const std::string& service_name, std::shared_ptr<IOnvifServer> srv);

private:
};

struct ServerConfigs;

namespace media
{
void AddProfileLifecycleHandlers(std::vector<HandlerSP>& handlers, const std::map<std::string, std::string>& ns,
		const std::shared_ptr<boost::property_tree::ptree>& configs,
		const utility::media::MediaProfilesManager& manager, bool media2);

void AddVideoEncoderHandlers(std::vector<HandlerSP>& handlers, const std::map<std::string, std::string>& ns,
		const std::shared_ptr<boost::property_tree::ptree>& config,
		const utility::media::MediaProfilesManager& manager, bool media2);

namespace util
{
std::string generate_rtsp_url(const ServerConfigs& server_configs,
	const std::string& profile_stream_url);

namespace pt = boost::property_tree;
void fill_soap_videosource_configuration(const pt::ptree& config_node, pt::ptree& videosource_node);

void fill_analytics_configuration(/*const pt::ptree& config_node,*/ pt::ptree& /*result*/);


} // namespace util
} // namespace media
} // namespace osrv
