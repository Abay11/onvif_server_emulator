#pragma once

#include <gst/rtsp-server/rtsp-server.h>
#include <memory>
#include <string>

class ILogger;

namespace osrv::rtsp
{
struct AudioBackchannelSettings
{
	std::string channel;
	std::string mode;
	std::string directory;
	std::string format;
	int level = 100;
};

class AudioBackchannels
{
public:
	AudioBackchannels(ILogger& logger, GMainContext* context);
	static void ValidatePlugins(const AudioBackchannelSettings& settings);
	static bool HasReceiveMedia(GstRTSPMedia* media);
	void AttachServer(GstRTSPServer* server);
	void AttachFactory(GstRTSPMediaFactory* factory, AudioBackchannelSettings settings);
	void Stop();

private:
	struct State;
	std::shared_ptr<State> state_;
};
} // namespace osrv::rtsp
