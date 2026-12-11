#pragma once

#include <boost/property_tree/ptree_fwd.hpp>
#include "rtsp/AudioBackchannel.h"
#include "rtsp/OsdRenderer.h"
#include "utility/ForwardAudio.h"
#include <functional>

#include <gst/gst.h>
#include <gst/rtsp-server/rtsp-server.h>

#include <string>
#include <thread>
#include <memory>
#include <optional>
#include <vector>

class ILogger;

namespace osrv
{
class RecordingArchive;
struct ServerConfigs;
namespace scene
{
class ISource;
}
namespace metadata { struct Settings; }
namespace event { class IEventSource; }
namespace rtsp
{
class MetadataStreams;
class VideoProducerPool;

G_BEGIN_DECLS

G_DECLARE_FINAL_TYPE(ReplayBin, replay_bin, REPLAY, BIN, GstBin);

G_DECLARE_FINAL_TYPE(OnvifFactory, onvif_factory, ONVIF, FACTORY, GstRTSPOnvifMediaFactory);

G_END_DECLS

struct AudioInfo
{
	const std::string codec;
	const unsigned int bitrate;
	const unsigned int samplerate;
};

struct VideoFileInput
{
	std::string path;
	bool numbered = false;
};

bool ValidateFileVideoSource(const std::string& path);

class Server
{
public:
	Server(ILogger* /*logger*/, ServerConfigs& /*server_configs*/, const std::optional<AudioInfo>& audio,
				 std::shared_ptr<event::IEventSource> event_source = {}, std::shared_ptr<scene::ISource> scenes = {});
	~Server();
	void run();
	unsigned short Port() const;
	void ConfigureProfile(const std::string& path, const std::string& encoder, std::shared_ptr<const metadata::Settings> settings, bool audio = false);
	void ConfigureChannelProfile(const std::string& path, const boost::property_tree::ptree* video,
															 const VideoFileInput* input,
															 std::optional<utility::media::ForwardAudio> audio,
															 std::shared_ptr<const metadata::Settings> settings,
										std::optional<AudioBackchannelSettings> backchannel = {}, bool validateOnly = false,
										OsdContext osd = {});
	void ConfigureAliasOsd(std::array<OsdContext, 2> contexts);
	void ConfigureRecording(const std::string& token);
	void RemoveRecording(const std::string& token);
	void SynchronizeProfile(const std::string& path);
	void RetainProfiles(const std::vector<std::string>& paths);
	void StopBackchannels();

private:
	ILogger* logger_;
	std::shared_ptr<event::IEventSource> event_source_;

	GMainLoop* loop_;
	GMainContext* context_;
	GstRTSPServer* server_;
	GstRTSPMountPoints* mounts_;
	GstRTSPMediaFactory* factoryHighStream_;
	GstRTSPMediaFactory* factoryLowStream_;
	GstRTSPMediaFactory* replayFactory_;

	ServerConfigs* server_configs_ = nullptr;

	std::thread worker_thread_;
	GstRTSPThread* client_thread_ = nullptr;
	guint listener_ = 0;
	GSource* session_cleanup_ = nullptr;
	std::unique_ptr<MetadataStreams> metadata_;
	std::unique_ptr<VideoProducerPool> producers_;
	std::unique_ptr<AudioBackchannels> backchannels_;
	struct Profiles;
	std::shared_ptr<Profiles> profiles_;
	std::string high_pipeline_, low_pipeline_, audio_pipeline_;
	bool file_sequence_ = false;
	std::array<std::shared_ptr<LiveOsdContext>, 2> alias_osd_;
	void InstallProfile(const std::string& path, std::string pipeline, std::string producer,
											std::shared_ptr<const metadata::Settings> settings,
										std::optional<AudioBackchannelSettings> backchannel = {},
									std::optional<utility::media::ForwardAudio> audio = {}, bool validateOnly = false, OsdContext osd = {});
	void OnContext(std::function<void()> work);
	void RetireProfile(const std::string& path, unsigned generation);
	void Shutdown();
};
} // namespace rtsp
} // namespace osrv
