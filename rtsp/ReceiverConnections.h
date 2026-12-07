#pragma once

#include "../onvif/RecordingArchive.h"

class ILogger;

namespace osrv::rtsp
{
class ReceiverConnections
{
public:
	ReceiverConnections(std::shared_ptr<RecordingArchive> archive, const ILogger& logger);

private:
	std::jthread worker_;
};
} // namespace osrv::rtsp
