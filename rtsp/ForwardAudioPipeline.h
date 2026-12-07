#pragma once

#include "../utility/ForwardAudio.h"

#include <gst/rtsp-server/rtsp-media.h>

namespace osrv::rtsp
{
std::string G726RtpBranch(const utility::media::AudioFormat& format, const std::string& payloader);
void AttachRfc3551Packing(GstRTSPMedia* media, unsigned bits);
} // namespace osrv::rtsp
