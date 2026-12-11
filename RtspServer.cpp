#include "RtspServer.h"
#include "Logger.h"
#include "Server.h"
#include "rtsp/MetadataStream.h"
#include "rtsp/VideoProducerPool.h"
#include "rtsp/ArchiveReplay.h"
#include "rtsp/ForwardAudioPipeline.h"
#include <boost/property_tree/ptree.hpp>
#include <cstring>
#include <format>
#include <future>
#include "utility/MetadataConfiguration.h"
#include <gst/rtp/gstrtcpbuffer.h>
#include <gst/video/video-event.h>
#include <mutex>
#include <map>
#include <vector>
#include <filesystem>
#include <fstream>
#include <regex>

#include "utility/AudioSourceReader.h"
#include "utility/VideoEncoding.h"
#include "include/MediaFormats.h"

#include <gst/gst.h>
#include <gst/rtsp-server/rtsp-server.h>
#include <gst/rtsp-server/rtsp-onvif-server.h>
#include <gst/rtsp-server/rtsp-onvif-media-factory.h>

GST_DEBUG_CATEGORY_STATIC(onvif_server_debug);
#define GST_CAT_DEFAULT (onvif_server_debug)

#define MAKE_AND_ADD(var, pipe, name, label, elem_name)                                                                \
	G_STMT_START                                                                                                         \
	{                                                                                                                    \
		if (G_UNLIKELY(!(var = (gst_element_factory_make(name, elem_name)))))                                              \
		{                                                                                                                  \
			GST_ERROR("Could not create element %s", name);                                                                  \
			goto label;                                                                                                      \
		}                                                                                                                  \
		if (G_UNLIKELY(!gst_bin_add(GST_BIN_CAST(pipe), var)))                                                             \
		{                                                                                                                  \
			GST_ERROR("Could not add element %s", name);                                                                     \
			goto label;                                                                                                      \
		}                                                                                                                  \
	}                                                                                                                    \
	G_STMT_END

namespace osrv::rtsp
{

// Give the G.726 payloader a restricted peer caps set before RTSP collects
// the stream. The named bin exposes the payloader through real ghost pads.
struct ForwardG726Pay
{
	GstBin parent;
};
struct ForwardG726PayClass
{
	GstBinClass parent;
};
G_DEFINE_TYPE(ForwardG726Pay, forward_g726_pay, GST_TYPE_BIN)

static void forward_g726_pay_class_init(ForwardG726PayClass* klass)
{
	gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "Forward G.726 RTP",
			"Generic/Bin", "Restricts the G.726 RTP encoding name", "ONVIF Server Emulator");
}

static void forward_g726_pay_init(ForwardG726Pay* bin)
{
	auto* pay = gst_element_factory_make("rtpg726pay", "pay");
	auto* filter = gst_element_factory_make("capsfilter", "format");
	if (!pay || !filter)
	{
		if (pay)
			gst_object_unref(pay);
		if (filter)
			gst_object_unref(filter);
		return;
	}
	g_object_set(pay, "force-aal2", TRUE, nullptr);
	gst_bin_add_many(GST_BIN(bin), pay, filter, nullptr);
	gst_element_link(pay, filter);
	for (const auto* name : {"sink", "src"})
	{
		auto* pad = gst_element_get_static_pad(std::string_view(name) == "sink" ? pay : filter, name);
		gst_element_add_pad(GST_ELEMENT(bin), gst_ghost_pad_new(name, pad));
		gst_object_unref(pad);
	}
}

static std::string ForwardAudioBranch(const utility::media::ForwardAudio& audio, unsigned index)
{
	const auto& format = *audio.format;
	// Use a repeatable, audible input signal based on the physical source token.
	unsigned hash = 2166136261u;
	for (unsigned char byte : audio.source)
		hash = (hash ^ byte) * 16777619u;
	auto branch = std::format(" audiotestsrc is-live=true freq={} ! audioconvert ! audioresample ! "
			"audio/x-raw,rate={},channels=1 ! ", 300 + hash % 1100, format.sampleRate * 1000);
	if (format.variant == "PCMU" || format.variant == "PCMA")
		return branch + std::format("{} ! {} name=pay{} pt={} ", format.variant == "PCMU" ? "mulawenc" : "alawenc",
				format.variant == "PCMU" ? "rtppcmupay" : "rtppcmapay", index, format.payload);
	const auto bitrate = format.bitrate * 1000;
	if (format.variant == "AAC")
		return branch + std::format("avenc_aac bitrate={} ! rtpmp4apay name=pay{} pt={} ", bitrate, index, format.payload);
	return branch + G726RtpBranch(format, "pay" + std::to_string(index));
}

std::string G726RtpBranch(const utility::media::AudioFormat& format, const std::string& payloader)
{
	const auto bitrate = format.bitrate * 1000;
	return std::format("avenc_g726 name=forward_g726_encoder bitrate={} ! audio/x-adpcm,bitrate={} ! "
		"forwardg726pay name={} pay::pt={} format::caps=\"application/x-rtp,encoding-name={}\" ",
		bitrate, bitrate, payloader, format.payload, format.rtpEncoding);
}

void AttachRfc3551Packing(GstRTSPMedia* media, unsigned bits)
{
	auto* pipeline = gst_rtsp_media_get_element(media);
	auto* encoder = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "forward_g726_encoder");
	if (!encoder)
	{
		gst_object_unref(pipeline);
		return;
	}
	auto* pad = gst_element_get_static_pad(encoder, "src");
	gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, +[](GstPad*, GstPadProbeInfo* info, gpointer data) {
		auto* buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
		GST_PAD_PROBE_INFO_DATA(info) = buffer;
		GstMapInfo map;
		if (!gst_buffer_map(buffer, &map, GST_MAP_READWRITE))
			return GST_PAD_PROBE_DROP;
		const auto packed = utility::media::PackG726Rfc3551(map.data, map.size, GPOINTER_TO_UINT(data));
		gst_buffer_unmap(buffer, &map);
		return packed ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
	}, GUINT_TO_POINTER(bits), nullptr);
	gst_object_unref(pad);
	gst_object_unref(encoder);
	gst_object_unref(pipeline);
}

struct _ReplayBin
{
	GstBin parent;

	GstEvent* incoming_seek;
	GstEvent* outgoing_seek;
	GstClockTime trickmode_interval;

	GstSegment segment;
	const GstSegment* incoming_segment;
	gboolean sent_segment;
	GstClockTime ts_offset;
	gint64 remainder;
	GstClockTime min_pts;
};

G_DEFINE_TYPE(ReplayBin, replay_bin, GST_TYPE_BIN);

static void replay_bin_init(ReplayBin* self)
{
	self->incoming_seek = NULL;
	self->outgoing_seek = NULL;
	self->trickmode_interval = 0;
	self->ts_offset = 0;
	self->sent_segment = FALSE;
	self->min_pts = GST_CLOCK_TIME_NONE;
}

static void replay_bin_class_init(ReplayBinClass* klass)
{
}

static GstElement* replay_bin_new(void)
{
	return GST_ELEMENT(g_object_new(replay_bin_get_type(), NULL));
}

static GstElement* create_replay_bin(GstElement* parent)
{
	GstElement *ret, *src, *timestampOSD, *enc;
	GstPad* ghost = nullptr;
	GstPad* padTmp = nullptr;

	ret = replay_bin_new();
	if (!gst_bin_add(GST_BIN(parent), ret))
	{
		gst_object_unref(ret);
		goto fail;
	}

	MAKE_AND_ADD(src, ret, "videotestsrc", fail, NULL);
	MAKE_AND_ADD(timestampOSD, ret, "timeoverlay", fail, NULL);
	MAKE_AND_ADD(enc, ret, "jpegenc", fail, NULL);

	static const int RUNNING_TIME = 2;
	g_object_set(timestampOSD, "time-mode", RUNNING_TIME, NULL);

	padTmp = gst_element_get_static_pad(enc, "src");
	if (!gst_element_add_pad(ret, gst_ghost_pad_new("src", padTmp)))
		goto fail;
	gst_object_unref(padTmp);

	if (!gst_element_link(src, timestampOSD))
		goto fail;
	{
		auto* caps = gst_caps_from_string("video/x-raw,format=I420");
		const bool linked = gst_element_link_filtered(timestampOSD, enc, caps);
		gst_caps_unref(caps);
		if (!linked)
			goto fail;
	}

done:
	return ret;

fail:
	ret = NULL;
	goto done;
}

struct _OnvifFactory
{
	GstRTSPOnvifMediaFactory parent;
};

G_DEFINE_TYPE(OnvifFactory, onvif_factory, GST_TYPE_RTSP_MEDIA_FACTORY);

static void onvif_factory_init(OnvifFactory* factory)
{
}

static GstElement* onvif_factory_create_element(GstRTSPMediaFactory* factory, const GstRTSPUrl* url)
{
	GstElement *replay_bin, *q1, /** parse,*/ *pay, *onvifts, *q2;
	GstElement* ret = gst_bin_new(NULL);
	GstElement* pbin = gst_bin_new("pay0");
	GstPad *sinkpad, *srcpad;

	if (!(replay_bin = create_replay_bin(ret)))
		goto fail;

	MAKE_AND_ADD(q1, pbin, "queue", fail, NULL);
	MAKE_AND_ADD(pay, pbin, "rtpjpegpay", fail, NULL);
	g_object_set(pay, "pt", 96u, NULL);
	MAKE_AND_ADD(onvifts, pbin, "rtponviftimestamp", fail, NULL);
	MAKE_AND_ADD(q2, pbin, "queue", fail, NULL);

	gst_bin_add(GST_BIN(ret), pbin);

	if (!gst_element_link_many(q1, /*parse,*/ pay, onvifts, q2, NULL))
		goto fail;

	sinkpad = gst_element_get_static_pad(q1, "sink");
	gst_element_add_pad(pbin, gst_ghost_pad_new("sink", sinkpad));
	gst_object_unref(sinkpad);

	if (!gst_element_link(replay_bin, pbin))
		goto fail;

	srcpad = gst_element_get_static_pad(q2, "src");
	gst_element_add_pad(pbin, gst_ghost_pad_new("src", srcpad));
	gst_object_unref(srcpad);

	g_object_set(onvifts, "set-t-bit", TRUE, "set-e-bit", TRUE, "ntp-offset", G_GUINT64_CONSTANT(0),
							 "drop-out-of-segment", FALSE, NULL);

	gst_element_set_clock(onvifts, gst_system_clock_obtain());

done:
	return ret;

fail:
	gst_object_unref(ret);
	ret = NULL;
	goto done;
}

static void onvif_factory_class_init(OnvifFactoryClass* klass)
{
	GstRTSPMediaFactoryClass* mf_class = GST_RTSP_MEDIA_FACTORY_CLASS(klass);

	mf_class->create_element = onvif_factory_create_element;
}

static GstRTSPMediaFactory* onvif_factory_new(void)
{
	GstRTSPMediaFactory* result;

	result = GST_RTSP_MEDIA_FACTORY(g_object_new(onvif_factory_get_type(), NULL));

	return result;
}
} // namespace osrv::rtsp

gchar* check_requirements_callback(GstRTSPClient* client, GstRTSPContext* context, char** requirements, gpointer)
{
	GString* unsupported = g_string_new("");
	for (auto tag = requirements; *tag; ++tag)
	{
		if (std::string_view(*tag) == GST_RTSP_ONVIF_REPLAY_REQUIREMENT)
			continue;
		bool supported = false;
		if (std::string_view(*tag) == GST_RTSP_ONVIF_BACKCHANNEL_REQUIREMENT && context && context->uri)
		{
			auto* mounts = gst_rtsp_client_get_mount_points(client);
			std::unique_ptr<gchar, decltype(&g_free)> path(gst_rtsp_mount_points_make_path(mounts, context->uri), g_free);
			int matched = 0;
			if (path)
			{
				// An established session keeps its factory snapshot across SOAP changes.
				auto* snapshot = context->session && context->method != GST_RTSP_DESCRIBE
						? gst_rtsp_session_dup_media(context->session, path.get(), &matched) : nullptr;
				if (snapshot)
				{
					supported = osrv::rtsp::AudioBackchannels::HasReceiveMedia(gst_rtsp_session_media_get_media(snapshot));
					g_object_unref(snapshot);
				}
				else if (auto* factory = gst_rtsp_mount_points_match(mounts, path.get(), &matched))
				{
					supported = GST_IS_RTSP_ONVIF_MEDIA_FACTORY(factory) &&
							gst_rtsp_onvif_media_factory_has_backchannel_support(GST_RTSP_ONVIF_MEDIA_FACTORY(factory));
					gst_object_unref(factory);
				}
			}
			gst_object_unref(mounts);
		}
		if (!supported)
		{
			if (unsupported->len) g_string_append(unsupported, ", ");
			g_string_append(unsupported, *tag);
		}
	}
	return g_string_free(unsupported, FALSE);
}

namespace
{
using JournalHandle = std::shared_ptr<osrv::SystemJournal>;
void release_journal(gpointer data, GClosure*)
{
	delete static_cast<JournalHandle*>(data);
}
struct ClientJournal
{
	JournalHandle journal;
	std::string peer;
};
void release_client_journal(gpointer data, GClosure*)
{
	delete static_cast<ClientJournal*>(data);
}
void journal_client_closed(GstRTSPClient*, gpointer data)
{
	auto& client = *static_cast<ClientJournal*>(data);
	client.journal->Add("info", "client", "RTSP", "RTSP client disconnected: " + client.peer);
}
} // namespace

void client_connected_callback(GstRTSPServer* self, GstRTSPClient* object, gpointer user_data)
{
	if (user_data)
	{
		auto journal = *static_cast<JournalHandle*>(user_data);
		auto connection = gst_rtsp_client_get_connection(object);
		const char* peer = connection ? gst_rtsp_connection_get_ip(connection) : nullptr;
		journal->Add("info", "client", "RTSP", std::string("RTSP client connected: ") + (peer ? peer : "unknown"));
		g_signal_connect_data(object, "closed", G_CALLBACK(journal_client_closed),
													new ClientJournal{journal, peer ? peer : "unknown"}, release_client_journal,
													GConnectFlags(0));
	}
	g_signal_connect_after(object, "check-requirements", G_CALLBACK(check_requirements_callback), nullptr);
	g_signal_connect(object, "play-request", G_CALLBACK(osrv::rtsp::MetadataStreams::OnPlay), nullptr);
}

namespace osrv
{
namespace rtsp
{
struct Server::Profiles
{
	struct Generation
	{
		std::string path;
		unsigned audio;
		unsigned g726Bits;
	};
	struct Client
	{
		std::map<std::string, unsigned, std::less<>> descriptions;
		std::optional<Generation> cached;
		GstRTSPMessage* internalRequest = nullptr;
		GstBuffer* goodbye = nullptr;
		guint8 rtcpChannel = 0;
	};
	struct Entry
	{
		std::shared_ptr<LiveOsdContext> osd = std::make_shared<LiveOsdContext>();
		std::string identity;
		std::optional<utility::media::ForwardAudio> audio;
		unsigned generation = 0;
		std::vector<std::shared_ptr<GWeakRef>> media;
	};
	std::mutex mutex;
	std::map<std::string, Entry> entries;
	unsigned generation = 0;

	static const Generation* MediaGeneration(GstRTSPMedia* media)
	{
		return media ? static_cast<const Generation*>(g_object_get_data(G_OBJECT(media), "osrv-profile-generation"))
								 : nullptr;
	}

	bool Current(const Generation& generation)
	{
		std::lock_guard lock(mutex);
		const auto entry = entries.find(generation.path);
		return entry != entries.end() && entry->second.generation == generation.audio;
	}

	static void Connect(GstRTSPServer*, GstRTSPClient* client, gpointer data)
	{
		auto& profiles = *static_cast<std::shared_ptr<Profiles>*>(data);
		auto* state = new Client;
		g_object_set_data_full(G_OBJECT(client), "osrv-profile-client", state,
				+[](gpointer data) { delete static_cast<Client*>(data); });
		g_signal_connect_data(client, "pre-describe-request", G_CALLBACK((+[](GstRTSPClient* client,
				GstRTSPContext* ctx, gpointer data) {
			auto& profiles = **static_cast<std::shared_ptr<Profiles>*>(data);
			auto& state = *static_cast<Client*>(g_object_get_data(G_OBJECT(client), "osrv-profile-client"));
			if (state.cached && state.cached->path == ctx->uri->abspath && !profiles.Current(*state.cached))
				return GST_RTSP_STS_METHOD_NOT_VALID_IN_THIS_STATE;
			return GST_RTSP_STS_OK;
		})), new std::shared_ptr<Profiles>(profiles), +[](gpointer value, GClosure*) {
			delete static_cast<std::shared_ptr<Profiles>*>(value);
		}, G_CONNECT_DEFAULT);
		g_signal_connect(client, "describe-request", G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* ctx, gpointer data) {
			auto& state = *static_cast<Client*>(data);
			state.cached.reset();
			if (const auto* generation = MediaGeneration(ctx->media))
			{
				state.cached = *generation;
				state.descriptions[generation->path] = generation->audio;
			}
		})), state);
		g_signal_connect_data(client, "pre-setup-request", G_CALLBACK((+[](GstRTSPClient* client,
				GstRTSPContext* ctx, gpointer data) {
			auto& profiles = **static_cast<std::shared_ptr<Profiles>*>(data);
			auto& state = *static_cast<Client*>(g_object_get_data(G_OBJECT(client), "osrv-profile-client"));
			if (const auto* generation = MediaGeneration(ctx->media))
			{
				const auto described = state.descriptions.find(generation->path);
				if (!profiles.Current(*generation) ||
						(described != state.descriptions.end() && described->second != generation->audio))
				{
					state.cached = *generation;
					return GST_RTSP_STS_METHOD_NOT_VALID_IN_THIS_STATE;
				}
			}
			return GST_RTSP_STS_OK;
		})), new std::shared_ptr<Profiles>(profiles), +[](gpointer value, GClosure*) {
			delete static_cast<std::shared_ptr<Profiles>*>(value);
		}, G_CONNECT_DEFAULT);
		g_signal_connect(client, "setup-request", G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext*, gpointer data) {
			static_cast<Client*>(data)->cached.reset();
		})), state);
		g_signal_connect_after(client, "send-message", G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* ctx,
				GstRTSPMessage* message, gpointer data) {
			const auto& state = *static_cast<Client*>(data);
			if (state.internalRequest && ctx->request == state.internalRequest)
			{
				// This is an application-initiated stop. Send the negotiated
				// stream's RTCP BYE in place of a response to a client request.
				gst_rtsp_message_unset(message);
				gst_rtsp_message_init_data(message, state.rtcpChannel);
				gst_rtsp_message_take_body_buffer(message, gst_buffer_ref(state.goodbye));
			}
		})), state);
	}
};

static void MarkReplayMedia(GstRTSPMediaFactory* factory)
{
	g_signal_connect(factory, "media-configure",
			G_CALLBACK((+[](GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer) {
				g_object_set_data(G_OBJECT(media), "osrv-replay-media", GINT_TO_POINTER(TRUE));
			})), nullptr);
}

static void SelectSessionTimeout(GstRTSPClient*, GstRTSPContext* ctx, GstRTSPMessage* message, gpointer data)
{
	GstRTSPStatusCode code;
	if (ctx->method != GST_RTSP_SETUP || !ctx->session || !ctx->media ||
			gst_rtsp_message_parse_response(message, &code, nullptr, nullptr) != GST_RTSP_OK ||
			code != GST_RTSP_STS_OK || g_object_get_data(G_OBJECT(ctx->session), "osrv-initial-setup"))
		return;

	g_object_set_data(G_OBJECT(ctx->session), "osrv-initial-setup", GINT_TO_POINTER(TRUE));
	if (!g_object_get_data(G_OBJECT(ctx->media), "osrv-replay-media"))
		return;

	const auto& timeout = *static_cast<const std::atomic<unsigned>*>(data);
	gst_rtsp_session_set_timeout(ctx->session, timeout.load());
	g_object_set(ctx->session, "extra-timeout", 0u, nullptr);
	gst_rtsp_session_touch(ctx->session);
	// GStreamer builds this header before emitting send-message.
	gst_rtsp_message_remove_header(message, GST_RTSP_HDR_SESSION, -1);
	gst_rtsp_message_take_header(message, GST_RTSP_HDR_SESSION, gst_rtsp_session_get_header(ctx->session));
}

static std::string metadata_branch(int index)
{
	return " appsrc name=metadata_src is-live=true format=time block=false max-bytes=262144 "
		"caps=application/x-onvif-metadata ! rtponvifmetadatapay name=pay" + std::to_string(index) + " pt=107 mtu=1200 ";
}

bool ValidateFileVideoSource(const std::string& path)
{
	if (path.empty())
		return false;

	std::error_code error;
	const bool still = std::filesystem::is_regular_file(path, error);
	const auto checkJpeg = [](const std::string& first) {
		std::ifstream file(first, std::ios::binary);
		if (file.get() != 0xff || file.get() != 0xd8 || file.get() != 0xff)
			throw std::invalid_argument("File streaming requires a readable JPEG still or JPEG sequence starting at index 0: " +
					first);
	};
	if (still)
	{
		checkJpeg(path);
		return false;
	}

	static const std::regex sequencePattern(R"(^([^%]*)%(?:0([1-9]))?d([^%]*)$)");
	std::smatch sequence;
	if (std::regex_match(path, sequence, sequencePattern))
	{
		const auto digits = sequence[2].matched ? sequence[2].str().front() - '0' : 1;
		const auto first = sequence[1].str() + std::string(digits, '0') + sequence[3].str();
		if (std::filesystem::is_regular_file(first, error))
		{
			checkJpeg(first);
			return true;
		}
		throw std::invalid_argument("File streaming requires a readable JPEG sequence starting at index 0: " + first);
	}
	throw std::invalid_argument("File streaming requires a readable JPEG still or a sequence with one %d or %0Nd placeholder: " +
			path);
}

static std::string FileVideoSource(const std::string& path, int frameRate, bool numbered)
{
	if (path.empty())
		return "videotestsrc is-live=true";

	std::unique_ptr<gchar, decltype(&g_free)> escaped(g_strescape(path.c_str(), nullptr), g_free);
	if (!numbered)
		return std::format("filesrc location=\"{}\" ! jpegdec ! imagefreeze is-live=true", escaped.get());

	return std::format("multifilesrc location=\"{}\" loop=true caps=image/jpeg,framerate={}/1 ! "
			"jpegdec ! videorate ! identity sync=true", escaped.get(), frameRate);
}

static std::string AliasVideoPipeline(const std::string& source)
{
	return source + " ! videoconvert ! videoscale ! videorate ! "
			"video/x-raw,format=I420,width=640,height=320,framerate=30/1" + OsdPipeline + " ! "
			"jpegenc ! image/jpeg,sof-marker=0 ! rtpjpegpay name=pay0 pt=96";
}

Server::Server(ILogger* logger, ServerConfigs& server_configs, const std::optional<AudioInfo>& audio,
							 std::shared_ptr<event::IEventSource> event_source, std::shared_ptr<scene::ISource> scenes)
		: logger_(logger), event_source_(std::move(event_source)), server_configs_(&server_configs)
{
	file_sequence_ = ValidateFileVideoSource(server_configs_->rtsp_streaming_file_);
	gst_init(NULL, NULL);
	for (const auto* element : {"jpegenc", "rtpjpegpay", "cairooverlay"})
	{
		auto* factory = gst_element_factory_find(element);
		if (!factory)
			throw std::runtime_error(std::string("Required GStreamer element is unavailable: ") + element);
		gst_object_unref(factory);
	}
	static const bool g726Registered =
			gst_element_register(nullptr, "forwardg726pay", GST_RANK_NONE, forward_g726_pay_get_type());
	if (!g726Registered)
		throw std::runtime_error("Cannot register the forward G.726 payloader");

	if (server_configs_->rtsp_metadata_enabled_)
	{
		if (!event_source_) throw std::runtime_error("RTSP metadata requires an event source");
		auto plugin = gst_element_factory_find("rtponvifmetadatapay");
		if (!plugin) throw std::runtime_error("RTSP metadata enabled but rtponvifmetadatapay is unavailable");
		gst_object_unref(plugin);
	}
	context_ = g_main_context_new();
	loop_ = g_main_loop_new(context_, FALSE);
	if (server_configs_->rtsp_metadata_enabled_)
		metadata_ = std::make_unique<MetadataStreams>(event_source_, *logger_, context_, std::move(scenes));

	/* create a server instance */
	server_ = server_configs_->archive ? NewArchiveReplayServer() : gst_rtsp_onvif_server_new();
	profiles_ = std::make_shared<Profiles>();
	g_signal_connect_data(server_, "client-connected", G_CALLBACK(Profiles::Connect),
			new std::shared_ptr<Profiles>(profiles_), +[](gpointer value, GClosure*) {
				delete static_cast<std::shared_ptr<Profiles>*>(value);
			}, G_CONNECT_DEFAULT);
	g_signal_connect(server_, "client-connected", G_CALLBACK((+[](GstRTSPServer*, GstRTSPClient* client, gpointer data) {
		g_signal_connect(client, "send-message", G_CALLBACK(SelectSessionTimeout), data);
	})), &server_configs_->replay_session_timeout);
	backchannels_ = std::make_unique<AudioBackchannels>(*logger_, context_);
	backchannels_->AttachServer(server_);
	g_object_set(server_, "service", "8554", NULL);
	gst_rtsp_server_set_address(server_, server_configs_->ipv4_address_.c_str());
	gst_rtsp_server_set_service(server_, server_configs_->rtsp_port_.c_str());

	g_signal_connect_data(server_, "client-connected", G_CALLBACK(client_connected_callback),
		new JournalHandle(server_configs_->journal), release_journal, GConnectFlags(0));

	if (server_configs_->archive)
		AttachArchiveReplay(server_, server_configs_->archive);
	mounts_ = gst_rtsp_server_get_mount_points(server_);

	factoryHighStream_ = gst_rtsp_media_factory_new();
	const auto fileSource = FileVideoSource(server_configs_->rtsp_streaming_file_, 30, file_sequence_);
	if (audio)
	{
		auto setup = utility::AudioSetupFactory().AudioSetup(audio->codec, audio->bitrate, audio->samplerate);
		const auto encode = " ! audioconvert ! audioresample ! audio/x-raw,rate=8000 ! " + setup->Encoding() +
				" ! " + setup->PayloadPluginName() + " name=pay1 pt=" + std::to_string(setup->PayloadNum());
		audio_pipeline_ = " audiotestsrc is-live=1" + encode;
	}
	high_pipeline_ = "( " + AliasVideoPipeline(fileSource);
	gst_rtsp_media_factory_set_launch(factoryHighStream_, (high_pipeline_ + audio_pipeline_ + " )").c_str());
	gst_rtsp_media_factory_set_shared(factoryHighStream_, TRUE);

	factoryLowStream_ = gst_rtsp_media_factory_new();
	low_pipeline_ = "( " + AliasVideoPipeline(fileSource) + " ";
	producers_ = std::make_unique<VideoProducerPool>(*logger_, context_, server_configs_->osd,
			server_configs_->ptz_controller);
	for (auto& context : alias_osd_) context = std::make_shared<LiveOsdContext>();
	AttachOsd(factoryHighStream_, alias_osd_[0], server_configs_->osd, server_configs_->ptz_controller);
	AttachOsd(factoryLowStream_, alias_osd_[1], server_configs_->osd, server_configs_->ptz_controller);
	gst_rtsp_media_factory_set_launch(factoryLowStream_, (low_pipeline_ + " )").c_str());
	gst_rtsp_media_factory_set_shared(factoryLowStream_, TRUE);

	replayFactory_ = onvif_factory_new();
	MarkReplayMedia(replayFactory_);
	gst_rtsp_media_factory_set_media_gtype(replayFactory_, GST_TYPE_RTSP_ONVIF_MEDIA);

	auto pool = gst_rtsp_address_pool_new();
	if (!gst_rtsp_address_pool_add_range(pool, GST_RTSP_ADDRESS_POOL_ANY_IPV4,
		GST_RTSP_ADDRESS_POOL_ANY_IPV4, server_configs_->rtp_port_min_, server_configs_->rtp_port_max_, 0))
	{
		g_object_unref(pool);
		throw std::runtime_error("Cannot configure RTP/RTCP UDP port range");
	}
	for (auto factory : {factoryHighStream_, factoryLowStream_, replayFactory_})
	{
		gst_rtsp_media_factory_set_address_pool(factory, pool);
	}
	g_object_unref(pool);

	gst_rtsp_mount_points_add_factory(mounts_, "/Live&HighStream", factoryHighStream_);
	gst_rtsp_mount_points_add_factory(mounts_, "/Live&LowStream", factoryLowStream_);
	if (server_configs_->archive)
		g_object_unref(replayFactory_);
	else
		gst_rtsp_mount_points_add_factory(mounts_, "/Recording0", replayFactory_);

	g_object_unref(mounts_);
};

void Server::ConfigureProfile(const std::string& path, const std::string& encoder,
															std::shared_ptr<const metadata::Settings> settings, bool audio)
{
	bool high = encoder == "VideoEncoderToken0";
	auto pipeline = encoder.empty() ? "( " : high ? high_pipeline_ : low_pipeline_;
	if (audio)
	{
		auto branch = audio_pipeline_;
		if (encoder.empty())
			branch.replace(branch.find("name=pay1"), 9, "name=pay0");
		pipeline += branch;
	}
	if (settings)
		pipeline += metadata_branch((encoder.empty() ? 0 : 1) + (audio ? 1 : 0));
	pipeline += " )";
	InstallProfile(path, std::move(pipeline), {}, std::move(settings));
}

void Server::ConfigureChannelProfile(const std::string& path, const boost::property_tree::ptree* video,
		const VideoFileInput* input, std::optional<utility::media::ForwardAudio> audio, std::shared_ptr<const metadata::Settings> settings,
		std::optional<AudioBackchannelSettings> backchannel, bool validateOnly, OsdContext osd)
{
	std::string pipeline = "( ";
	std::string producer;
	unsigned index = 0;
	if (video)
	{
		const auto settings = utility::media::ReadJpegSettings(*video);
		const auto& filePath = input ? input->path : server_configs_->rtsp_streaming_file_;
		const auto source = FileVideoSource(filePath, settings.frameRate, input ? input->numbered : file_sequence_);
		producer = std::format("{} ! videoconvert ! videoscale ! videorate ! "
				"video/x-raw,format=I420,width={},height={},framerate={}/1{} ! "
				"jpegenc quality={} ! image/jpeg,sof-marker=0", source, settings.width, settings.height,
				settings.frameRate, OsdPipeline, utility::media::JpegQuality(settings.quality));
		if (filePath.empty())
			pipeline += "appsrc name=shared_video format=time is-live=true block=false max-buffers=8 max-bytes=0";
		else
		{
			pipeline += producer;
			producer.clear();
		}
		pipeline += " ! rtpjpegpay name=pay0 pt=96 ";
		++index;
	}
	if (audio)
		pipeline += ForwardAudioBranch(*audio, index++);
	if (settings)
		pipeline += metadata_branch(index);
	pipeline += " )";
	InstallProfile(path, std::move(pipeline), std::move(producer), std::move(settings), std::move(backchannel),
			std::move(audio), validateOnly, std::move(osd));
}

void Server::ConfigureAliasOsd(std::array<OsdContext, 2> contexts)
{
	for (std::size_t index = 0; index < contexts.size(); ++index)
	{
		auto previous = alias_osd_[index]->load();
		if (!previous || *previous != contexts[index])
			alias_osd_[index]->store(std::make_shared<const OsdContext>(std::move(contexts[index])));
	}
}

void Server::InstallProfile(const std::string& path, std::string pipeline, std::string producer,
							std::shared_ptr<const metadata::Settings> settings,
							std::optional<AudioBackchannelSettings> backchannel,
							std::optional<utility::media::ForwardAudio> audio, bool validateOnly, OsdContext osd)
{
	if (settings && !metadata_)
		throw std::logic_error("Metadata transport is disabled");
	auto identity = pipeline + "\n" + producer + "\n" + (settings ? settings->identity : "");
	if (audio)
		identity += "\n" + audio->source;
	if (backchannel)
		identity += std::format("\n{}\n{}\n{}\n{}\n{}", backchannel->channel, backchannel->mode, backchannel->directory,
				backchannel->format, backchannel->level);
	{
		std::lock_guard lock(profiles_->mutex);
		const auto entry = profiles_->entries.find(path);
		if (entry != profiles_->entries.end() && entry->second.identity == identity)
		{
			if (!validateOnly)
			{
				auto previous = entry->second.osd->load();
				if (!previous || *previous != osd)
					entry->second.osd->store(std::make_shared<const OsdContext>(std::move(osd)));
			}
			return;
		}
	}
	if (validateOnly)
	{
		for (const auto& launch : {pipeline, producer.empty() ? std::string{} : producer + " ! appsink"})
		{
			if (launch.empty())
				continue;
			GError* error = nullptr;
			auto* parsed = gst_parse_launch_full(launch.c_str(), nullptr, GST_PARSE_FLAG_FATAL_ERRORS, &error);
			if (parsed)
				gst_object_unref(parsed);
			if (error)
			{
				auto message = std::string(error->message);
				g_error_free(error);
				throw std::runtime_error(message);
			}
			if (!parsed)
				throw std::runtime_error("Cannot build live RTSP pipeline");
		}
		return;
	}
	OnContext([&, this] {
		unsigned generation;
		bool retire;
		auto* factory = backchannel ? GST_RTSP_MEDIA_FACTORY(gst_rtsp_onvif_media_factory_new())
																: gst_rtsp_media_factory_new();
		if (backchannel)
			backchannels_->AttachFactory(factory, std::move(*backchannel));
		gst_rtsp_media_factory_set_launch(factory, pipeline.c_str());
		gst_rtsp_media_factory_set_shared(factory, TRUE);
		if (settings)
			metadata_->Attach(factory, settings);
		auto* pool = gst_rtsp_media_factory_get_address_pool(factoryHighStream_);
		gst_rtsp_media_factory_set_address_pool(factory, pool);
		g_object_unref(pool);
		std::shared_ptr<LiveOsdContext> context;
		{
			std::lock_guard lock(profiles_->mutex);
			auto& entry = profiles_->entries[path];
			retire = entry.generation && entry.audio != audio;
			if (!entry.generation || retire)
				entry.generation = ++profiles_->generation;
			generation = entry.generation;
			entry.audio = audio;
			entry.identity = identity;
			context = entry.osd;
			context->store(std::make_shared<const OsdContext>(std::move(osd)));
		}
		if (!producer.empty())
			producers_->Attach(factory, std::move(producer), context);
		else
			AttachOsd(factory, context, server_configs_->osd, server_configs_->ptz_controller);
		using Attachment = std::pair<std::shared_ptr<Profiles>, Profiles::Generation>;
		const unsigned bits = audio && audio->format->variant == "G726" ? audio->format->bitrate / 8 : 0;
		g_signal_connect_data(factory, "media-configure", G_CALLBACK((+[](GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer data) {
			auto& [profiles, generation] = *static_cast<Attachment*>(data);
			if (generation.g726Bits)
				AttachRfc3551Packing(media, generation.g726Bits);
			g_object_set_data_full(G_OBJECT(media), "osrv-profile-generation", new Profiles::Generation(generation),
					+[](gpointer data) { delete static_cast<Profiles::Generation*>(data); });
			auto weak = std::shared_ptr<GWeakRef>(new GWeakRef, [](auto ref) {
				g_weak_ref_clear(ref);
				delete ref;
			});
			g_weak_ref_init(weak.get(), media);
			std::lock_guard lock(profiles->mutex);
			auto& streams = profiles->entries.at(generation.path).media;
			std::erase_if(streams, [](const auto& weak) {
				auto object = g_weak_ref_get(weak.get());
				if (object)
					g_object_unref(object);
				return !object;
			});
			streams.push_back(std::move(weak));
		})), new Attachment(profiles_, {path, generation, bits}),
			+[](gpointer data, GClosure*) { delete static_cast<Attachment*>(data); }, G_CONNECT_DEFAULT);
		gst_rtsp_mount_points_add_factory(mounts_, path.c_str(), factory);
		if (retire)
			RetireProfile(path, generation);
	});
}

void Server::OnContext(std::function<void()> work)
{
	auto* context = client_thread_ ? client_thread_->context : nullptr;
	if (!context || g_main_context_is_owner(context))
	{
		work();
		return;
	}
	auto task = std::make_unique<std::packaged_task<void()>>(std::move(work));
	auto result = task->get_future();
	auto* source = g_idle_source_new();
	g_source_set_priority(source, G_PRIORITY_DEFAULT);
	g_source_set_callback(source, +[](gpointer data) {
		(*static_cast<std::packaged_task<void()>*>(data))();
		return G_SOURCE_REMOVE;
	}, task.release(), +[](gpointer data) { delete static_cast<std::packaged_task<void()>*>(data); });
	g_source_attach(source, context);
	g_source_unref(source);
	result.get();
}

static GstBuffer* RtcpGoodbye(GstRTSPStreamTransport* transport)
{
	guint ssrc = g_random_int();
	GstStructure* sdes = nullptr;
	if (auto* session = gst_rtsp_stream_get_rtpsession(gst_rtsp_stream_transport_get_stream(transport)))
	{
		g_object_get(session, "internal-ssrc", &ssrc, "sdes", &sdes, nullptr);
		g_object_unref(session);
	}
	const auto* cname = sdes ? gst_structure_get_string(sdes, "cname") : nullptr;
	if (!cname)
		cname = "onvif-emulator";
	auto* buffer = gst_rtcp_buffer_new(512);
	GstRTCPBuffer compound = GST_RTCP_BUFFER_INIT;
	GstRTCPPacket packet;
	gst_rtcp_buffer_map(buffer, GST_MAP_READWRITE, &compound);
	gst_rtcp_buffer_add_packet(&compound, GST_RTCP_TYPE_RR, &packet);
	gst_rtcp_packet_rr_set_ssrc(&packet, ssrc);
	gst_rtcp_buffer_add_packet(&compound, GST_RTCP_TYPE_SDES, &packet);
	gst_rtcp_packet_sdes_add_item(&packet, ssrc);
	gst_rtcp_packet_sdes_add_entry(&packet, GST_RTCP_SDES_CNAME, std::min<std::size_t>(strlen(cname), 255),
			reinterpret_cast<const guint8*>(cname));
	gst_rtcp_buffer_add_packet(&compound, GST_RTCP_TYPE_BYE, &packet);
	gst_rtcp_packet_bye_add_ssrc(&packet, ssrc);
	gst_rtcp_buffer_unmap(&compound);
	if (sdes)
		gst_structure_free(sdes);
	return buffer;
}

void Server::RetireProfile(const std::string& path, unsigned generation)
{
	const auto stale = [&](GstRTSPSession* session) {
		int matched = 0;
		auto* media = gst_rtsp_session_dup_media(session, path.c_str(), &matched);
		if (!media)
			return false;
		const auto* mounted = Profiles::MediaGeneration(gst_rtsp_session_media_get_media(media));
		const bool remove = mounted && mounted->path == path && mounted->audio != generation;
		g_object_unref(media);
		return remove;
	};
	auto* clients = gst_rtsp_server_client_filter(server_,
			+[](GstRTSPServer*, GstRTSPClient*, gpointer) { return GST_RTSP_FILTER_REF; }, nullptr);
	const auto url = "rtsp://127.0.0.1" + path;
	for (auto* entry = clients; entry; entry = entry->next)
	{
		auto* client = GST_RTSP_CLIENT(entry->data);
		auto* state = static_cast<Profiles::Client*>(g_object_get_data(G_OBJECT(client), "osrv-profile-client"));
		auto* sessions = gst_rtsp_client_session_filter(client, nullptr, nullptr);
		for (auto* item = sessions; item; item = item->next)
		{
			auto* session = GST_RTSP_SESSION(item->data);
			if (!stale(session))
				continue;
			int matched = 0;
			auto* media = gst_rtsp_session_dup_media(session, path.c_str(), &matched);
			auto* transports = gst_rtsp_session_media_get_transports(media);
			g_object_unref(media);
			for (guint index = 0; index < transports->len; ++index)
			{
				auto* stream = static_cast<GstRTSPStreamTransport*>(g_ptr_array_index(transports, index));
				if (!stream)
					continue;
				const auto* transport = gst_rtsp_stream_transport_get_transport(stream);
				if (!transport || transport->lower_transport != GST_RTSP_LOWER_TRANS_TCP)
					continue;
				auto* goodbye = RtcpGoodbye(stream);
				if (state->goodbye)
				{
					gst_rtsp_stream_transport_send_rtcp(stream, goodbye);
					gst_buffer_unref(goodbye);
				}
				else
				{
					state->goodbye = goodbye;
					state->rtcpChannel = transport->interleaved.max;
				}
			}
			g_ptr_array_unref(transports);
			if (!state->goodbye)
				continue;
			// GStreamer clears the client's interleaved channel registrations
			// through TEARDOWN. The send-message handler emits the BYE above.
			GstRTSPMessage request = {};
			gst_rtsp_message_init_request(&request, GST_RTSP_TEARDOWN, url.c_str());
			gst_rtsp_message_add_header(&request, GST_RTSP_HDR_SESSION, gst_rtsp_session_get_sessionid(session));
			state->internalRequest = &request;
			gst_rtsp_client_handle_message(client, &request);
			state->internalRequest = nullptr;
			gst_rtsp_message_unset(&request);
			gst_buffer_unref(state->goodbye);
			state->goodbye = nullptr;
		}
		g_list_free_full(sessions, g_object_unref);
	}
	g_list_free_full(clients, g_object_unref);

	// UDP sessions can outlive their control connection. Release just the
	// matching media and keep any other media in the same session.
	auto* pool = gst_rtsp_server_get_session_pool(server_);
	auto* sessions = gst_rtsp_session_pool_filter(pool, nullptr, nullptr);
	for (auto* item = sessions; item; item = item->next)
	{
		auto* session = GST_RTSP_SESSION(item->data);
		if (!stale(session))
			continue;
		int matched = 0;
		auto* media = gst_rtsp_session_dup_media(session, path.c_str(), &matched);
		if (media && !gst_rtsp_session_release_media(session, media))
			gst_rtsp_session_pool_remove(pool, session);
		if (media)
			g_object_unref(media);
	}
	g_list_free_full(sessions, g_object_unref);
	g_object_unref(pool);
}

void Server::ConfigureRecording(const std::string& token)
{
	const auto path = "/onvif/replay/" + token;
	int matched = 0;
	if (auto* existing = gst_rtsp_mount_points_match(mounts_, path.c_str(), &matched))
	{
		gst_object_unref(existing);
		if (matched == static_cast<int>(path.size()))
			return;
	}
	const auto entry = server_configs_->archive->Recording(token);
	if (!entry)
		throw std::invalid_argument("The recording does not exist");
	auto* factory = ArchiveFactory(server_configs_->archive, token);
	MarkReplayMedia(factory);
	auto* pool = gst_rtsp_media_factory_get_address_pool(factoryHighStream_);
	gst_rtsp_media_factory_set_address_pool(factory, pool);
	g_object_unref(pool);
	gst_rtsp_mount_points_add_factory(mounts_, path.c_str(), factory);
}

void Server::RemoveRecording(const std::string& token)
{
	const auto path = "/onvif/replay/" + token;
	gst_rtsp_mount_points_remove_factory(mounts_, path.c_str());
}

void Server::RetainProfiles(const std::vector<std::string>& paths)
{
	OnContext([&, this] {
		std::vector<std::string> retired;
		{
			std::lock_guard lock(profiles_->mutex);
			std::erase_if(profiles_->entries, [&](const auto& entry) {
				if (std::ranges::find(paths, entry.first) != paths.end())
					return false;
				gst_rtsp_mount_points_remove_factory(mounts_, entry.first.c_str());
				retired.push_back(entry.first);
				return true;
			});
		}
		for (const auto& path : retired)
			RetireProfile(path, 0);
	});
}

void Server::SynchronizeProfile(const std::string& path)
{
	std::vector<GstRTSPMedia*> streams;
	{
		std::lock_guard lock(profiles_->mutex);
		auto entry = profiles_->entries.find(path);
		if (entry == profiles_->entries.end())
			return;
		for (const auto& weak : entry->second.media)
			if (auto media = g_weak_ref_get(weak.get()))
				streams.push_back(GST_RTSP_MEDIA(media));
	}
	for (auto media : streams)
	{
		MetadataStreams::Synchronize(media);
		auto element = gst_rtsp_media_get_element(media);
		gst_element_send_event(element, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
		gst_object_unref(element);
		g_object_unref(media);
	}
}

Server::~Server()
{
	if (worker_thread_.joinable())
	{
		// An attached source always runs on the worker, even when stop races its
		// initial entry to g_main_loop_run(). A direct quit could lose that race.
		auto stop = g_idle_source_new();
		g_source_set_callback(
				stop,
				+[](gpointer data) -> gboolean {
					auto self = static_cast<Server*>(data);
					self->Shutdown();
					g_main_loop_quit(self->loop_);
					return G_SOURCE_REMOVE;
				},
				this, nullptr);
		g_source_attach(stop, context_);
		g_source_unref(stop);
		worker_thread_.join();
	}
	else
		Shutdown();
	if (client_thread_)
		gst_rtsp_thread_stop(client_thread_);
	g_object_unref(server_);
	g_main_loop_unref(loop_);
	g_main_context_unref(context_);
}

void Server::Shutdown()
{
	if (producers_) producers_->Stop();
	if (session_cleanup_)
	{
		g_source_destroy(session_cleanup_);
		g_source_unref(session_cleanup_);
		session_cleanup_ = nullptr;
	}
	if (listener_)
	{
		if (auto source = g_main_context_find_source_by_id(context_, listener_)) g_source_destroy(source);
		listener_ = 0;
	}
	StopBackchannels();
	if (metadata_) metadata_->Stop();
	auto clients = gst_rtsp_server_client_filter(server_,
			+[](GstRTSPServer*, GstRTSPClient*, gpointer) { return GST_RTSP_FILTER_REF; }, nullptr);
	for (auto entry = clients; entry; entry = entry->next)
	{
		gst_rtsp_client_close(GST_RTSP_CLIENT(entry->data));
		g_object_unref(entry->data);
	}
	g_list_free(clients);
	auto pool = gst_rtsp_server_get_session_pool(server_);
	gst_rtsp_session_pool_filter(pool,
			+[](GstRTSPSessionPool*, GstRTSPSession*, gpointer) { return GST_RTSP_FILTER_REMOVE; }, nullptr);
	g_object_unref(pool);
}

void Server::StopBackchannels()
{
	if (backchannels_)
		backchannels_->Stop();
}

unsigned short Server::Port() const
{
	return static_cast<unsigned short>(gst_rtsp_server_get_bound_port(server_));
}

void Server::run()
{
	if (worker_thread_.joinable()) throw std::logic_error("RTSP server is already running");
	// Keep the pool's client-control context alive across disconnects. All
	// clients use this single context, including both halves of a tunnel.
	// Mount activation runs here so SETUP cannot race retirement.
	auto* threads = gst_rtsp_server_get_thread_pool(server_);
	gst_rtsp_thread_pool_set_max_threads(threads, 1);
	client_thread_ = gst_rtsp_thread_pool_get_thread(threads, GST_RTSP_THREAD_TYPE_CLIENT, nullptr);
	g_object_unref(threads);
	if (!client_thread_)
		throw std::runtime_error("Cannot start RTSP client control thread");
	listener_ = gst_rtsp_server_attach(server_, context_);
	if (!listener_) throw std::runtime_error("Cannot bind RTSP server listener");
	session_cleanup_ = g_timeout_source_new_seconds(5);
	g_source_set_callback(session_cleanup_, +[](gpointer data) -> gboolean {
		gst_rtsp_session_pool_cleanup(GST_RTSP_SESSION_POOL(data));
		return G_SOURCE_CONTINUE;
	}, gst_rtsp_server_get_session_pool(server_), +[](gpointer data) { g_object_unref(data); });
	g_source_attach(session_cleanup_, client_thread_->context);
	logger_->Info("RTSP Server is running. Available URIs:\n" + server_configs_->RtspAddress() +
			"Live&HighStream\n" + server_configs_->RtspAddress() + "Live&LowStream");
	worker_thread_ = std::thread([this]() {
		g_main_context_push_thread_default(context_);
		g_main_loop_run(loop_);
		g_main_context_pop_thread_default(context_);
	});
}
} // namespace rtsp
} // namespace osrv
