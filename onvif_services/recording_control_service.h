#pragma once

#include "IOnvifService.h"
#include "../onvif/RecordingArchive.h"

namespace utility::media { class ChannelTopology; }

namespace osrv
{
RecordingArchive::Tree RecordingControlCapabilities(const utility::media::ChannelTopology& topology,
		const std::vector<RecordingArchive::Entry>& saved);
class RecordingControlService : public IOnvifService
{
public:
	RecordingControlService(const std::string& uri, const std::string& name, std::shared_ptr<IOnvifServer> server);
};
} // namespace osrv
