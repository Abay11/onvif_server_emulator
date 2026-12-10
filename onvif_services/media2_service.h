#pragma once

#include "IOnvifService.h"

#include "../HttpServerFwd.h"

#include "../Server.h"

#include <boost/property_tree/ptree_fwd.hpp>

#include <string>

class ILogger;

namespace osrv
{
struct ServerConfigs;

class Media2Service : public IOnvifService
{
public:
	Media2Service(const std::string& service_uri, const std::string& service_name, std::shared_ptr<IOnvifServer> srv);
};

namespace media2
{
boost::property_tree::ptree Capabilities(const boost::property_tree::ptree& configs,
		const utility::media::MediaProfilesManager& manager, const ServerConfigs& server);

namespace util
{
std::string generate_snapshot_url(const ServerConfigs& server_configs);

using ptree = boost::property_tree::ptree;
// functions throw an exception if error occured
void profile_to_soap(const ptree& profile_config, const ptree& configs_file, ptree& result,
										 const utility::media::MediaProfilesManager& profilesMgr);
void fill_video_encoder(const ptree& config_node, ptree& videoencoder_node);

template <typename T> std::string to_value_list(const std::vector<T>& list)
{
	std::stringstream ss;
	for (const auto& t : list)
	{
		if (!ss.str().empty())
		{
			ss << " ";
		}
		ss << t;
	}

	return ss.str();
}
} // namespace util
} // namespace media2
} // namespace osrv