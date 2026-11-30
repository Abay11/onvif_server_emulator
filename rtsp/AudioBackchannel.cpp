#include "AudioBackchannel.h"
#include "../Logger.h"
#include "../utility/AudioBackchannelFormats.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/rtp/gstrtpbuffer.h>
#include <gst/rtsp-server/rtsp-onvif-server.h>
#include <gst/sdp/gstsdpmessage.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <vector>

namespace osrv::rtsp
{
namespace
{
using utility::media::BackchannelClockRate;
using utility::media::BackchannelFormats;
using namespace std::chrono_literals;
constexpr auto SessionKey = "onvif-audio-backchannel";
constexpr auto RawCaps = "audio/x-raw,format=S16LE,rate=8000,channels=1,layout=interleaved";

std::string RtpCaps(size_t index)
{
	const auto& format = BackchannelFormats[index];
	return std::format("application/x-rtp,media=(string)audio,encoding-name=(string){},"
										 "clock-rate=(int){},payload=(int){}",
										 format.encoding, BackchannelClockRate, format.payload);
}

struct GstReference
{
	void operator()(gpointer object) const
	{
		if (object)
			gst_object_unref(object);
	}
};
template <class T> using GstPtr = std::unique_ptr<T, GstReference>;

struct AudioBackchannelMedia
{
	GstRTSPOnvifMedia parent;
};
struct AudioBackchannelMediaClass
{
	GstRTSPOnvifMediaClass parent;
};

G_DEFINE_TYPE(AudioBackchannelMedia, audio_backchannel_media, GST_TYPE_RTSP_ONVIF_MEDIA)

gboolean SetupSdp(GstRTSPMedia* media, GstSDPMessage* sdp, GstSDPInfo* info)
{
	const auto* session = g_object_get_data(G_OBJECT(media), SessionKey);
	if (!session)
	{
		auto* standard = static_cast<GstRTSPMediaClass*>(g_type_class_peek(GST_TYPE_RTSP_MEDIA));
		return standard->setup_sdp(media, sdp, info);
	}
	auto* onvif = GST_RTSP_MEDIA_CLASS(audio_backchannel_media_parent_class);
	if (!onvif->setup_sdp(media, sdp, info))
		return FALSE;

	// The parent registers every PT with rtpbin, but serializes one SDP section per caps structure.
	if (sdp->medias->len < BackchannelFormats.size())
		return FALSE;
	const auto start = sdp->medias->len - BackchannelFormats.size();
	auto* receive = &g_array_index(sdp->medias, GstSDPMedia, start);
	for (size_t i = 1; i < BackchannelFormats.size(); ++i)
	{
		const auto& format = BackchannelFormats[i];
		const auto payload = std::to_string(format.payload);
		const auto mapping = std::format("{} {}/{}", format.payload, format.encoding, BackchannelClockRate);
		gst_sdp_media_add_format(receive, payload.c_str());
		gst_sdp_media_add_attribute(receive, "rtpmap", mapping.c_str());
		gst_sdp_media_uninit(&g_array_index(sdp->medias, GstSDPMedia, start + i));
	}
	g_array_remove_range(sdp->medias, start + 1, BackchannelFormats.size() - 1);
	return TRUE;
}

void audio_backchannel_media_class_init(AudioBackchannelMediaClass* klass)
{
	GST_RTSP_MEDIA_CLASS(klass)->setup_sdp = SetupSdp;
}
void audio_backchannel_media_init(AudioBackchannelMedia*)
{
}

// RFC 3551 packs whole codewords from the low end of each group of bytes.
// avdec_g726 consumes those same codewords starting at the high end.
void RepackG726(const guint8* input, guint8* output, size_t size, unsigned bits)
{
	const unsigned mask = (1u << bits) - 1;
	unsigned source = 0, destination = 0, sourceBits = 0, destinationBits = 0;
	for (size_t i = 0; i < size; ++i)
	{
		source |= static_cast<unsigned>(input[i]) << sourceBits;
		sourceBits += 8;
		while (sourceBits >= bits)
		{
			destination = (destination << bits) | (source & mask);
			source >>= bits;
			sourceBits -= bits;
			destinationBits += bits;
			if (destinationBits >= 8)
			{
				destinationBits -= 8;
				*output++ = (destination >> destinationBits) & 0xff;
			}
		}
	}
}

struct Packet
{
	size_t index;
	std::shared_ptr<GstBuffer> data;
};

std::optional<Packet> ReadPacket(GstBuffer* buffer)
{
	GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
	if (!gst_rtp_buffer_map(buffer, GST_MAP_READ, &rtp))
		return {};
	const auto pt = gst_rtp_buffer_get_payload_type(&rtp);
	const auto found = std::ranges::find(BackchannelFormats, pt, &utility::media::BackchannelFormat::payload);
	const auto length = gst_rtp_buffer_get_payload_len(&rtp);
	const auto valid =
			found != BackchannelFormats.end() && length > 0 && (!found->g726Bits || (length * 8) % found->g726Bits == 0);
	GstBuffer* converted = nullptr;
	if (valid && found->g726Bits)
	{
		converted = gst_buffer_new_allocate(nullptr, length, nullptr);
		GstMapInfo map;
		if (gst_buffer_map(converted, &map, GST_MAP_WRITE))
		{
			RepackG726(static_cast<const guint8*>(gst_rtp_buffer_get_payload(&rtp)), map.data, length, found->g726Bits);
			gst_buffer_unmap(converted, &map);
			GST_BUFFER_PTS(converted) = GST_BUFFER_PTS(buffer);
			GST_BUFFER_DURATION(converted) =
					gst_util_uint64_scale(length * 8 / found->g726Bits, GST_SECOND, BackchannelClockRate);
		}
		else
		{
			gst_buffer_unref(converted);
			converted = nullptr;
		}
	}
	else if (valid)
		converted = gst_buffer_ref(buffer);
	gst_rtp_buffer_unmap(&rtp);
	if (!converted)
		return {};
	return Packet{static_cast<size_t>(found - BackchannelFormats.begin()),
								std::shared_ptr<GstBuffer>(converted, [](GstBuffer* data) { gst_buffer_unref(data); })};
}

std::string Destination(const AudioBackchannelSettings& settings)
{
	if (settings.mode == "speaker")
		return "autoaudiosink name=speaker";
	if (settings.format == "wav")
		return "wavenc ! filesink name=capture async=false sync=false";
	if (settings.format == "mp3")
		return "lamemp3enc target=bitrate bitrate=24 cbr=true ! filesink name=capture async=false sync=false";
	return "filesink name=capture async=false sync=false";
}

class Capture
{
public:
	explicit Capture(const AudioBackchannelSettings& settings) : settings_(settings)
	{
	}
	~Capture()
	{
		if (pipeline_)
			gst_element_set_state(pipeline_.get(), GST_STATE_NULL);
		if (!temporary_.empty())
		{
			std::error_code ignored;
			std::filesystem::remove(temporary_, ignored);
		}
	}

	void Start()
	{
		auto launch = std::format("funnel name=decoded ! volume volume={} ! queue max-size-time=500000000 ! {} ",
															settings_.level / 100.0, Destination(settings_));
		for (size_t i = 0; i < BackchannelFormats.size(); ++i)
		{
			const auto& format = BackchannelFormats[i];
			const auto caps =
					format.depayloader
							? RtpCaps(i)
							: std::format(
										"audio/"
										"x-adpcm,layout=(string)g726,rate=(int)8000,channels=(int)1,bitrate=(int){},block_align=(int){}",
										format.bitrate * 1000, format.g726Bits);
			launch += std::format("appsrc name=codec{} max-buffers=32 leaky-type=downstream max-bytes=0 "
														"is-live=true format=time caps=\"{}\" ! ",
														i, caps);
			if (format.depayloader)
				launch += std::string(format.depayloader) + " ! ";
			launch += std::format("{} ! audioconvert ! {} ! decoded. ", format.decoder, RawCaps);
		}
		GError* error = nullptr;
		pipeline_.reset(gst_parse_launch(launch.c_str(), &error));
		if (error)
		{
			const std::string message = error->message;
			g_error_free(error);
			throw std::runtime_error(message);
		}
		if (!pipeline_)
			throw std::runtime_error("cannot create destination pipeline");
		bus_.reset(gst_element_get_bus(pipeline_.get()));
		for (size_t i = 0; i < BackchannelFormats.size(); ++i)
			sources_[i].reset(gst_bin_get_by_name(GST_BIN(pipeline_.get()), ("codec" + std::to_string(i)).c_str()));

		if (settings_.mode == "file")
		{
			temporary_ = (std::filesystem::path(settings_.directory) / (settings_.channel + "-XXXXXX")).string();
			const auto fd = mkstemp(temporary_.data());
			if (fd < 0)
			{
				temporary_.clear();
				throw std::runtime_error("cannot create capture file");
			}
			close(fd);
			complete_ = temporary_ + "." + settings_.format;
			GstPtr<GstElement> sink(gst_bin_get_by_name(GST_BIN(pipeline_.get()), "capture"));
			g_object_set(sink.get(), "location", temporary_.c_str(), nullptr);
		}
		if (gst_element_set_state(pipeline_.get(), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
		{
			CheckError();
			throw std::runtime_error("cannot start audio destination");
		}
		if (settings_.mode == "speaker")
		{
			GstPtr<GstElement> sink(gst_bin_get_by_name(GST_BIN(pipeline_.get()), "speaker"));
			GstPtr<GstElement> fallback(gst_bin_get_by_name(GST_BIN(sink.get()), "fake-audio-sink"));
			if (fallback)
				throw std::runtime_error("no default audio device is available");
		}
	}

	void Push(const Packet& packet)
	{
		auto* buffer = gst_buffer_copy(packet.data.get());
		const auto timestamp = GST_BUFFER_PTS(buffer);
		if (GST_CLOCK_TIME_IS_VALID(timestamp))
		{
			if (!GST_CLOCK_TIME_IS_VALID(timestampOrigin_))
				timestampOrigin_ = timestamp;
			GST_BUFFER_PTS(buffer) = timestamp >= timestampOrigin_ ? timestamp - timestampOrigin_ : 0;
			GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
		}
		if (gst_app_src_push_buffer(GST_APP_SRC(sources_[packet.index].get()), buffer) != GST_FLOW_OK)
			throw std::runtime_error("audio destination rejected a packet");
	}
	void CheckError()
	{
		if (auto* message = gst_bus_pop_filtered(bus_.get(), GST_MESSAGE_ERROR))
			ThrowError(message);
	}
	void Complete()
	{
		for (const auto& source : sources_)
			gst_app_src_end_of_stream(GST_APP_SRC(source.get()));
		auto* next = gst_bus_timed_pop_filtered(bus_.get(), 1500 * GST_MSECOND,
																						static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
		if (!next)
			throw std::runtime_error("timed out finalizing audio destination");
		if (GST_MESSAGE_TYPE(next) == GST_MESSAGE_ERROR)
			ThrowError(next);
		gst_message_unref(next);
		gst_element_set_state(pipeline_.get(), GST_STATE_NULL);
		if (!complete_.empty())
		{
			// link() cannot overwrite a completed capture, even if a previous temporary name is reused.
			if (link(temporary_.c_str(), complete_.c_str()) != 0)
				throw std::runtime_error("cannot publish completed capture file");
		}
	}

private:
	[[noreturn]] static void ThrowError(GstMessage* message)
	{
		GError* error = nullptr;
		gst_message_parse_error(message, &error, nullptr);
		const std::string reason = error ? error->message : "audio destination error";
		g_clear_error(&error);
		gst_message_unref(message);
		throw std::runtime_error(reason);
	}

	AudioBackchannelSettings settings_;
	GstPtr<GstElement> pipeline_;
	GstPtr<GstBus> bus_;
	std::array<GstPtr<GstElement>, BackchannelFormats.size()> sources_;
	GstClockTime timestampOrigin_ = GST_CLOCK_TIME_NONE;
	std::string temporary_, complete_;
};

class Receiver
{
public:
	Receiver(AudioBackchannelSettings settings, ILogger& logger, std::function<void(Receiver*, bool)> release)
			: settings_(std::move(settings)), logger_(logger), release_(std::move(release))
	{
	}
	~Receiver()
	{
		Close();
	}

	const std::string& Channel() const
	{
		return settings_.channel;
	}
	void Play()
	{
		std::lock_guard lock(mutex_);
		if (closed_)
			return;
		if (!worker_.joinable())
			worker_ = std::thread([this] { Worker(); });
		playing_ = true;
	}
	void Pause()
	{
		std::lock_guard lock(mutex_);
		playing_ = false;
	}
	void Push(Packet packet)
	{
		std::lock_guard lock(mutex_);
		if (!playing_ || closed_)
			return;
		if (pending_.size() == 64)
			pending_.pop_front();
		pending_.push_back(std::move(packet));
		wake_.notify_one();
	}
	void Close()
	{
		std::lock_guard closing(closeMutex_);
		{
			std::lock_guard lock(mutex_);
			closed_ = true;
		}
		wake_.notify_one();
		if (worker_.joinable())
			worker_.join();
	}

private:
	void Worker()
	{
		bool failed = false;
		try
		{
			std::unique_ptr<Capture> capture;
			for (;;)
			{
				std::optional<Packet> packet;
				{
					std::unique_lock lock(mutex_);
					wake_.wait_for(lock, 50ms, [&] { return closed_ || !pending_.empty(); });
					if (pending_.empty() && closed_)
						break;
					if (!pending_.empty())
					{
						packet = std::move(pending_.front());
						pending_.pop_front();
					}
				}
				if (packet)
				{
					if (!capture)
					{
						capture = std::make_unique<Capture>(settings_);
						capture->Start();
					}
					capture->Push(*packet);
				}
				if (capture)
					capture->CheckError();
			}
			if (capture)
				capture->Complete();
		}
		catch (const std::exception& error)
		{
			failed = true;
			logger_.Error("Audio backchannel channel " + settings_.channel + " destination " +
										(settings_.mode == "file" ? settings_.directory : "default speaker") + ": " + error.what());
			std::lock_guard lock(mutex_);
			closed_ = true;
			pending_.clear();
		}
		release_(this, failed);
	}

	AudioBackchannelSettings settings_;
	ILogger& logger_;
	std::function<void(Receiver*, bool)> release_;
	std::thread worker_;
	std::mutex mutex_, closeMutex_;
	std::condition_variable wake_;
	std::deque<Packet> pending_;
	bool playing_ = false, closed_ = false;
};

using ReceiverHandle = std::shared_ptr<Receiver>;

ReceiverHandle Session(GstRTSPMedia* media)
{
	if (media)
		if (auto* stored = static_cast<ReceiverHandle*>(g_object_get_data(G_OBJECT(media), SessionKey)))
			return *stored;
	return {};
}

bool IsReceiveSetup(GstRTSPContext* context)
{
	return context->method == GST_RTSP_SETUP && context->stream && !gst_rtsp_stream_is_sender(context->stream);
}
} // namespace

struct AudioBackchannels::State
{
	State(ILogger& logger, GMainContext* context) : logger(logger), context(g_main_context_ref(context))
	{
		g_weak_ref_init(&sessionPool, nullptr);
	}
	~State()
	{
		g_weak_ref_clear(&sessionPool);
		g_main_context_unref(context);
	}

	struct Lease
	{
		std::weak_ptr<Receiver> receiver;
		GstRTSPClient* client;
		std::string session;
	};

	ILogger& logger;
	GMainContext* context;
	GWeakRef sessionPool;
	std::mutex mutex;
	std::map<std::string, Lease> leases;
	bool stopping = false;

	bool Reserve(const ReceiverHandle& receiver, GstRTSPClient* client, GstRTSPSession* session)
	{
		std::lock_guard lock(mutex);
		if (stopping)
			return false;
		auto& lease = leases[receiver->Channel()];
		if (const auto owner = lease.receiver.lock())
			return owner == receiver && lease.client == client && session &&
						 lease.session == gst_rtsp_session_get_sessionid(session);
		lease = {receiver, client, {}};
		return true;
	}

	void Setup(const ReceiverHandle& receiver, GstRTSPSession* session)
	{
		std::lock_guard lock(mutex);
		if (auto entry = leases.find(receiver->Channel());
				entry != leases.end() && entry->second.receiver.lock() == receiver)
			entry->second.session = gst_rtsp_session_get_sessionid(session);
	}

	std::string Release(Receiver* receiver, bool pendingOnly = false)
	{
		std::lock_guard lock(mutex);
		auto entry = leases.find(receiver->Channel());
		if (entry == leases.end() || (pendingOnly && !entry->second.session.empty()) ||
				entry->second.receiver.lock().get() != receiver)
			return {};
		auto session = std::move(entry->second.session);
		leases.erase(entry);
		return session;
	}

	void Finish(Receiver* receiver, bool failed)
	{
		auto session = Release(receiver);
		if (!failed || session.empty())
			return;
		GstPtr<GstRTSPSessionPool> pool(GST_RTSP_SESSION_POOL(g_weak_ref_get(&sessionPool)));
		if (!pool)
			return;
		// Session removal can unprepare media and join the receiver. Dispatch it away from that worker.
		struct Removal
		{
			Removal(GstRTSPSessionPool* target, std::string id) : id(std::move(id))
			{
				g_weak_ref_init(&pool, G_OBJECT(target));
			}
			~Removal()
			{
				g_weak_ref_clear(&pool);
			}
			GWeakRef pool;
			std::string id;
		};
		auto* source = g_idle_source_new();
		g_source_set_callback(
				source,
				+[](gpointer data) -> gboolean {
					auto& removal = *static_cast<Removal*>(data);
					GstPtr<GstRTSPSessionPool> pool(GST_RTSP_SESSION_POOL(g_weak_ref_get(&removal.pool)));
					if (pool)
					{
						GstPtr<GstRTSPSession> session(gst_rtsp_session_pool_find(pool.get(), removal.id.c_str()));
						if (session)
							gst_rtsp_session_pool_remove(pool.get(), session.get());
					}
					return G_SOURCE_REMOVE;
				},
				new Removal(pool.get(), std::move(session)), +[](gpointer data) { delete static_cast<Removal*>(data); });
		g_source_attach(source, context);
		g_source_unref(source);
	}

	bool Owns(const ReceiverHandle& receiver, GstRTSPClient* client, GstRTSPSession* session)
	{
		if (!session)
			return false;
		std::lock_guard lock(mutex);
		const auto entry = leases.find(receiver->Channel());
		return entry != leases.end() && entry->second.receiver.lock() == receiver && entry->second.client == client &&
					 entry->second.session == gst_rtsp_session_get_sessionid(session);
	}

	template <class Predicate> void Close(Predicate predicate)
	{
		std::vector<ReceiverHandle> receivers;
		{
			std::lock_guard lock(mutex);
			for (const auto& [_, lease] : leases)
				if (predicate(lease))
					if (auto receiver = lease.receiver.lock())
						receivers.push_back(std::move(receiver));
		}
		for (const auto& receiver : receivers)
		{
			receiver->Close();
			Release(receiver.get());
		}
	}
};

void AudioBackchannels::ValidatePlugins(const AudioBackchannelSettings& settings)
{
	auto check = [&](const char* plugin) {
		GstPtr<GstElementFactory> found(gst_element_factory_find(plugin));
		if (!found)
			throw std::runtime_error("Audio backchannel channel " + settings.channel + " (" + settings.mode +
															 ") requires GStreamer element " + plugin);
	};
	for (const auto* plugin : {"appsink", "appsrc", "funnel", "audioconvert", "volume", "queue"})
		check(plugin);
	for (const auto& format : BackchannelFormats)
	{
		if (format.depayloader)
			check(format.depayloader);
		check(format.decoder);
	}
	if (settings.mode == "speaker")
		check("autoaudiosink");
	else
	{
		check("filesink");
		if (settings.format == "wav")
			check("wavenc");
		if (settings.format == "mp3")
			check("lamemp3enc");
	}
}

AudioBackchannels::AudioBackchannels(ILogger& logger, GMainContext* context)
		: state_(std::make_shared<State>(logger, context))
{
}

bool AudioBackchannels::HasReceiveMedia(GstRTSPMedia* media)
{
	return static_cast<bool>(Session(media));
}

void AudioBackchannels::AttachFactory(GstRTSPMediaFactory* factory, AudioBackchannelSettings settings)
{
	std::string caps;
	for (size_t i = 0; i < BackchannelFormats.size(); ++i)
	{
		if (!caps.empty())
			caps += "; ";
		caps += RtpCaps(i);
	}
	const auto launch = "appsink name=depay_backchannel caps=\"" + caps +
											"\" emit-signals=true sync=false async=false max-buffers=16 drop=true";
	gst_rtsp_onvif_media_factory_set_backchannel_launch(GST_RTSP_ONVIF_MEDIA_FACTORY(factory), launch.c_str());
	gst_rtsp_media_factory_set_media_gtype(factory, audio_backchannel_media_get_type());

	using FactoryData = std::pair<std::shared_ptr<State>, AudioBackchannelSettings>;
	g_signal_connect_data(
			factory, "media-configure", G_CALLBACK((+[](GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer data) {
				auto& [state, settings] = *static_cast<FactoryData*>(data);
				GstPtr<GstElement> bin(gst_rtsp_media_get_element(media));
				GstPtr<GstElement> sink(gst_bin_get_by_name(GST_BIN(bin.get()), "depay_backchannel"));
				if (!sink)
					return;
				auto receiver = std::make_shared<Receiver>(
						settings, state->logger, [state](Receiver* target, bool failed) { state->Finish(target, failed); });
				g_object_set_data_full(
						G_OBJECT(media), SessionKey, new ReceiverHandle(receiver),
						+[](gpointer data) { delete static_cast<ReceiverHandle*>(data); });
				using Weak = std::weak_ptr<Receiver>;
				g_signal_connect_data(
						sink.get(), "new-sample", G_CALLBACK((+[](GstAppSink* app, gpointer data) -> GstFlowReturn {
							auto* sample = gst_app_sink_pull_sample(app);
							if (!sample)
								return GST_FLOW_OK;
							if (auto receiver = static_cast<Weak*>(data)->lock())
								if (auto packet = ReadPacket(gst_sample_get_buffer(sample)))
									receiver->Push(std::move(*packet));
							gst_sample_unref(sample);
							return GST_FLOW_OK;
						})),
						new Weak(receiver), +[](gpointer data, GClosure*) { delete static_cast<Weak*>(data); }, G_CONNECT_DEFAULT);
				g_signal_connect(media, "unprepared", G_CALLBACK((+[](GstRTSPMedia* media, gpointer) {
													 if (auto receiver = Session(media))
														 receiver->Close();
												 })),
												 nullptr);
			})),
			new FactoryData(state_, std::move(settings)),
			+[](gpointer data, GClosure*) { delete static_cast<FactoryData*>(data); }, G_CONNECT_DEFAULT);
}

void AudioBackchannels::AttachServer(GstRTSPServer* server)
{
	using Handle = std::shared_ptr<State>;
	auto destroy = +[](gpointer data, GClosure*) { delete static_cast<Handle*>(data); };
	g_signal_connect_data(
			server, "client-connected", G_CALLBACK((+[](GstRTSPServer*, GstRTSPClient* client, gpointer data) {
				auto state = *static_cast<Handle*>(data);
				auto destroy = +[](gpointer data, GClosure*) { delete static_cast<Handle*>(data); };
				g_signal_connect_data(
						client, "pre-setup-request",
						G_CALLBACK((+[](GstRTSPClient* client, GstRTSPContext* ctx, gpointer data) -> GstRTSPStatusCode {
							if (!IsReceiveSetup(ctx))
								return GST_RTSP_STS_OK;
							if (auto receiver = Session(ctx->media))
								return (*static_cast<Handle*>(data))->Reserve(receiver, client, ctx->session)
													 ? GST_RTSP_STS_OK
													 : GST_RTSP_STS_NOT_ENOUGH_BANDWIDTH;
							return GST_RTSP_STS_OK;
						})),
						new Handle(state), destroy, G_CONNECT_DEFAULT);
				g_signal_connect_data(
						client, "send-message",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* ctx, GstRTSPMessage* message, gpointer data) {
							if (!ctx)
								return;
							GstRTSPStatusCode status;
							if (gst_rtsp_message_parse_response(message, &status, nullptr, nullptr) != GST_RTSP_OK)
								return;
							auto receiver = Session(ctx->media);
							if (!receiver)
								return;
							const auto state = *static_cast<Handle*>(data);
							if (IsReceiveSetup(ctx))
							{
								if (status == GST_RTSP_STS_OK)
									state->Setup(receiver, ctx->session);
								else
									state->Release(receiver.get(), true);
							}
						})),
						new Handle(state), destroy, G_CONNECT_DEFAULT);
				g_signal_connect_data(client, "play-request",
															G_CALLBACK((+[](GstRTSPClient* client, GstRTSPContext* ctx, gpointer data) {
																if (auto receiver = Session(ctx->media);
																		receiver && (*static_cast<Handle*>(data))->Owns(receiver, client, ctx->session))
																	receiver->Play();
															})),
															new Handle(state), destroy, G_CONNECT_DEFAULT);
				g_signal_connect(client, "pause-request", G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* ctx, gpointer) {
													 if (auto receiver = Session(ctx->media))
														 receiver->Pause();
												 })),
												 nullptr);
				g_signal_connect_data(
						client, "closed", G_CALLBACK((+[](GstRTSPClient* client, gpointer data) {
							(*static_cast<Handle*>(data))->Close([client](const auto& lease) { return lease.client == client; });
						})),
						new Handle(state), destroy, G_CONNECT_DEFAULT);
			})),
			new Handle(state_), destroy, G_CONNECT_DEFAULT);
	GstPtr<GstRTSPSessionPool> pool(gst_rtsp_server_get_session_pool(server));
	g_weak_ref_set(&state_->sessionPool, G_OBJECT(pool.get()));
	g_signal_connect_data(pool.get(), "session-removed",
												G_CALLBACK((+[](GstRTSPSessionPool*, GstRTSPSession* session, gpointer data) {
													const std::string id = gst_rtsp_session_get_sessionid(session);
													(*static_cast<Handle*>(data))->Close([&](const auto& lease) { return lease.session == id; });
												})),
												new Handle(state_), destroy, G_CONNECT_DEFAULT);
}

void AudioBackchannels::Stop()
{
	{
		std::lock_guard lock(state_->mutex);
		state_->stopping = true;
	}
	state_->Close([](const auto&) { return true; });
}
} // namespace osrv::rtsp
