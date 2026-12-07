#pragma once

#include "IOnvifService.h"
#include "../onvif/RecordingArchive.h"

namespace utility::media { class ChannelTopology; }

namespace osrv
{
RecordingArchive::Tree RecordingConfigurationXml(const RecordingArchive::Configuration& configuration);
RecordingArchive::Tree RecordingTrackConfigurationXml(const RecordingArchive::Track& track);
RecordingArchive::Tree RecordingJobConfigurationXml(const RecordingArchive::JobRecord& job);
RecordingArchive::Tree RecordingJobStateXml(const RecordingArchive::JobRecord& job, const RecordingArchive::JobState& state);
RecordingArchive::Tree RecordingControlCapabilities(const utility::media::ChannelTopology& topology,
		const std::vector<RecordingArchive::Entry>& saved, std::size_t standaloneCapacity = 16,
		bool receiverEnabled = false);
class RecordingControlService : public IOnvifService
{
public:
	RecordingControlService(const std::string& uri, const std::string& name, std::shared_ptr<IOnvifServer> server);
};
} // namespace osrv
