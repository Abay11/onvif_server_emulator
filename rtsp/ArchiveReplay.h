#pragma once

#include "../onvif/RecordingArchive.h"

#include <gst/rtsp-server/rtsp-server.h>
#include <memory>

namespace osrv::rtsp
{
GstRTSPMediaFactory* ArchiveFactory(std::shared_ptr<RecordingArchive> archive, std::string recording);
GstRTSPServer* NewArchiveReplayServer();
void AttachArchiveReplay(GstRTSPServer* server, std::shared_ptr<RecordingArchive> archive);
} // namespace osrv::rtsp
