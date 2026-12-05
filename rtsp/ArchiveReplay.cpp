#include "ArchiveReplay.h"
#include "../utility/AudioSourceReader.h"
#include "../utility/VideoEncoding.h"

#include <gst/app/gstappsrc.h>
#include <gst/rtsp/gstrtsprange.h>
#include <gst/rtsp-server/rtsp-onvif-client.h>
#include <gst/rtsp-server/rtsp-onvif-server.h>

#include <atomic>

#include <algorithm>
#include <format>
#include <mutex>

namespace osrv::rtsp
{
namespace
{
constexpr std::uint64_t NtpEpoch = 2208988800ULL * GST_SECOND;
using Nano = std::chrono::nanoseconds;
using Time = RecordingArchive::Time;
using Archive = std::shared_ptr<RecordingArchive>;

constexpr const char* TimestampElements[] = {"archive_stamp", "archive_audio_stamp", "archive_metadata_stamp"};

struct ReplayPosition
{
	GstClockTime offset = NtpEpoch;
	guint sequence = 0;
};

struct ReplayState
{
	std::mutex mutex;
	std::optional<ReplayPosition> pending;
	bool immediate = false;
	std::vector<gulong> inactiveProbes;
};

using State = std::shared_ptr<ReplayState>;

State* GetReplayState(GstRTSPMedia* media)
{
	return media ? static_cast<State*>(g_object_get_data(G_OBJECT(media), "onvif-archive-state")) : nullptr;
}

struct TrackClock
{
	State state;
	ReplayPosition position;
};

void ConfigureReplayClock(GstRTSPMedia* media)
{
	auto state = std::make_shared<ReplayState>();
	state->inactiveProbes.resize(gst_rtsp_media_n_streams(media));
	g_object_set_data_full(G_OBJECT(media), "onvif-archive-state", new State(state),
			+[](gpointer data) { delete static_cast<State*>(data); });
	auto* root = gst_rtsp_media_get_element(media);
	for (const auto* name : TimestampElements)
		if (auto* stamp = gst_bin_get_by_name_recurse_up(GST_BIN(root), name))
		{
			auto* sink = gst_element_get_static_pad(stamp, "sink");
			gst_pad_add_probe(sink,
					static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH),
					+[](GstPad* pad, GstPadProbeInfo* info, gpointer data) {
						auto& clock = *static_cast<TrackClock*>(data);
						const auto type = GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info));
						if (type == GST_EVENT_FLUSH_STOP)
						{
							std::scoped_lock lock(clock.state->mutex);
							if (clock.state->pending)
								clock.position = *clock.state->pending;
						}
						else if (type == GST_EVENT_SEGMENT)
						{
							auto* timestamp = gst_pad_get_parent_element(pad);
							g_object_set(timestamp, "cseq", clock.position.sequence, nullptr);
							gst_object_unref(timestamp);
							// The element reads its ntp-offset property at startup. Inject the
							// new absolute offset before the first packet of each seek segment.
							auto* event = gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
									gst_structure_new("GstOnvifTimestamp", "ntp-offset", G_TYPE_UINT64,
											clock.position.offset, "discont", G_TYPE_BOOLEAN, TRUE, nullptr));
							gst_pad_send_event(pad, event);
						}
						return GST_PAD_PROBE_OK;
					},
					new TrackClock{state, {}}, +[](gpointer data) { delete static_cast<TrackClock*>(data); });
			gst_object_unref(sink);
			gst_object_unref(stamp);
		}
	gst_object_unref(root);
}

void ConfigureMetadata(GstRTSPMedia* media)
{
	auto* root = gst_rtsp_media_get_element(media);
	auto* app = GST_APP_SRC(gst_bin_get_by_name_recurse_up(GST_BIN(root), "recorded_metadata"));
	gst_object_unref(root);
	if (!app)
		return;
	using Position = std::atomic<GstClockTime>;
	GstAppSrcCallbacks callbacks{};
	callbacks.seek_data = +[](GstAppSrc*, guint64 offset, gpointer data) -> gboolean {
		static_cast<Position*>(data)->store(offset);
		return TRUE;
	};
	callbacks.need_data = +[](GstAppSrc* app, guint, gpointer data) {
		static constexpr std::string_view document = R"(<tt:MetadataStream xmlns:tt="http://www.onvif.org/ver10/schema"/>)";
		auto* buffer = gst_buffer_new_allocate(nullptr, document.size(), nullptr);
		gst_buffer_fill(buffer, 0, document.data(), document.size());
		GST_BUFFER_PTS(buffer) = static_cast<Position*>(data)->fetch_add(GST_SECOND);
		GST_BUFFER_DURATION(buffer) = GST_SECOND;
		gst_app_src_push_buffer(app, buffer);
	};
	gst_app_src_set_callbacks(
			app, &callbacks, new Position(0), +[](gpointer data) { delete static_cast<Position*>(data); });
	gst_object_unref(app);
}

GstRTSPStatusCode ReplayRange(GstRTSPClient*, GstRTSPContext* context, gpointer data)
{
	const auto* token =
			context->media ? static_cast<const char*>(g_object_get_data(G_OBJECT(context->media), "onvif-archive-recording"))
										 : nullptr;
	if (!token)
		return GST_RTSP_STS_OK;
	const auto& archive = *static_cast<Archive*>(data);
	const auto view = archive->Read();
	const auto entry = std::ranges::find(view.entries, token, &RecordingArchive::Entry::token);
	if (entry == view.entries.end())
		return GST_RTSP_STS_NOT_FOUND;

	const auto coverage = view.Coverage(*entry);
	if (coverage.empty())
		return GST_RTSP_STS_INVALID_RANGE;
	Time start = coverage.front().start;
	Time stop = Time::max();
	bool absoluteRange = false;
	gchar* value = nullptr;
	if (gst_rtsp_message_get_header(context->request, GST_RTSP_HDR_RANGE, &value, 0) == GST_RTSP_OK)
	{
		GstRTSPTimeRange* parsed = nullptr;
		if (gst_rtsp_range_parse(value, &parsed) != GST_RTSP_OK)
			return GST_RTSP_STS_INVALID_RANGE;
		std::unique_ptr<GstRTSPTimeRange, decltype(&gst_rtsp_range_free)> range(parsed, gst_rtsp_range_free);
		GstClockTime from, to;
		if (!gst_rtsp_range_get_times(range.get(), &from, &to))
			return GST_RTSP_STS_INVALID_RANGE;
		if (range->unit == GST_RTSP_RANGE_CLOCK)
		{
			absoluteRange = true;
			const auto maxClock = NtpEpoch + static_cast<GstClockTime>(Nano::max().count());
			if (!GST_CLOCK_TIME_IS_VALID(from) || from > maxClock || (GST_CLOCK_TIME_IS_VALID(to) && to > maxClock))
				return GST_RTSP_STS_INVALID_RANGE;
			const auto utc = [](GstClockTime value) {
				using Rep = Nano::rep;
				return Time{Nano{value >= NtpEpoch ? static_cast<Rep>(value - NtpEpoch) :
												   -static_cast<Rep>(NtpEpoch - value)}};
			};
			start = utc(from);
			if (GST_CLOCK_TIME_IS_VALID(to))
				stop = utc(to);
		}
		else if (range->unit != GST_RTSP_RANGE_NPT || from != 0 || GST_CLOCK_TIME_IS_VALID(to))
			return GST_RTSP_STS_INVALID_RANGE;
	}
	if (gst_rtsp_message_get_header(context->request, GST_RTSP_HDR_SCALE, &value, 0) == GST_RTSP_OK)
	{
		const std::string_view scale(value);
		if (scale != "1" && scale != "1.0")
			return GST_RTSP_STS_OPTION_NOT_SUPPORTED;
	}

	for (const auto& interval : coverage)
	{
		const auto begin = std::max(interval.start, start);
		const auto end = std::min(interval.end, stop);
		if (end <= begin)
			continue;
		using Micros = std::chrono::microseconds;
		const auto duration = std::chrono::time_point_cast<Micros>(end) - std::chrono::time_point_cast<Micros>(begin);
		const auto seconds = std::chrono::duration<double>(duration).count();
		const auto range = std::format("npt=0-{:.9f}", seconds);
		gst_rtsp_message_remove_header(context->request, GST_RTSP_HDR_RANGE, -1);
		gst_rtsp_message_add_header(context->request, GST_RTSP_HDR_RANGE, range.c_str());
		auto& state = **GetReplayState(context->media);
		const bool immediate = absoluteRange &&
				gst_rtsp_session_media_get_rtsp_state(context->sessmedia) == GST_RTSP_STATE_PLAYING &&
				gst_rtsp_message_get_header_by_name(context->request, "Immediate", &value, 0) == GST_RTSP_OK &&
				g_ascii_strcasecmp(value, "yes") == 0;
		ReplayPosition position{std::chrono::duration_cast<Nano>(begin.time_since_epoch()).count() + NtpEpoch};
		if (gst_rtsp_message_get_header(context->request, GST_RTSP_HDR_CSEQ, &value, 0) == GST_RTSP_OK)
			position.sequence = static_cast<guint>(g_ascii_strtoull(value, nullptr, 10) & 0xff);
		std::scoped_lock lock(state.mutex);
		state.pending = position;
		state.immediate = immediate;
		return GST_RTSP_STS_OK;
	}
	return GST_RTSP_STS_INVALID_RANGE;
}

void GateUnnegotiatedTracks(GstRTSPMedia* media, ReplayState& state)
{
	for (guint index = 0; index < state.inactiveProbes.size(); ++index)
	{
		auto* stream = gst_rtsp_media_get_stream(media, index);
		auto& probe = state.inactiveProbes[index];
		const bool complete = gst_rtsp_stream_is_complete(stream);
		if (complete == (probe == 0))
			continue;
		auto* source = gst_rtsp_stream_get_srcpad(stream);
		auto* peer = gst_pad_get_peer(source);
		auto* rtpbin = gst_pad_get_parent_element(peer);
		const auto name = std::format("send_rtp_src_{}", index);
		auto* pad = gst_element_get_static_pad(rtpbin, name.c_str());
		gst_object_unref(rtpbin);
		gst_object_unref(peer);
		gst_object_unref(source);
		if (complete)
		{
			gst_pad_remove_probe(pad, probe);
			probe = 0;
		}
		else
		{
			// DESCRIBE needs every track. Once PLAY unblocks the RTSP streams,
			// keep unused senders from pushing data into an unlinked RTP output.
			probe = gst_pad_add_probe(pad,
					static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BLOCK | GST_PAD_PROBE_TYPE_BUFFER |
							GST_PAD_PROBE_TYPE_BUFFER_LIST),
					+[](GstPad*, GstPadProbeInfo*, gpointer) { return GST_PAD_PROBE_OK; }, nullptr, nullptr);
		}
		gst_object_unref(pad);
	}
}

void ConfigureUdpPacing(GstRTSPMedia* media, gboolean rateControl)
{
	// GStreamer applies Rate-Control to TCP appsinks and RTCP reports. Its
	// UDP RTP sinks still synchronize to the clock unless configured here.
	for (guint index = 0; index < gst_rtsp_media_n_streams(media); ++index)
	{
		auto* stream = gst_rtsp_media_get_stream(media, index);
		g_autoptr(GSocket) rtp4 = gst_rtsp_stream_get_rtp_socket(stream, G_SOCKET_FAMILY_IPV4);
		g_autoptr(GSocket) rtp6 = gst_rtsp_stream_get_rtp_socket(stream, G_SOCKET_FAMILY_IPV6);
		if (!rtp4 && !rtp6)
			continue;
		g_autoptr(GstBin) bin = gst_rtsp_stream_get_joined_bin(stream);
		g_autoptr(GstIterator) sinks = gst_bin_iterate_sinks(bin);
		GValue item = G_VALUE_INIT;
		while (gst_iterator_next(sinks, &item) == GST_ITERATOR_OK)
		{
			auto* sink = GST_ELEMENT(g_value_get_object(&item));
			auto* factory = gst_element_get_factory(sink);
			if (factory && g_str_equal(GST_OBJECT_NAME(factory), "multiudpsink"))
			{
				g_autoptr(GSocket) socket4 = nullptr;
				g_autoptr(GSocket) socket6 = nullptr;
				g_object_get(sink, "socket", &socket4, "socket-v6", &socket6, nullptr);
				if ((rtp4 && rtp4 == socket4) || (rtp6 && rtp6 == socket6))
					g_object_set(sink, "sync", rateControl, nullptr);
			}
			g_value_unset(&item);
		}
	}
}

struct ArchiveClient
{
	GstRTSPOnvifClient parent;
};
struct ArchiveClientClass
{
	GstRTSPOnvifClientClass parent;
};
G_DEFINE_TYPE(ArchiveClient, archive_client, GST_TYPE_RTSP_ONVIF_CLIENT)

void archive_client_init(ArchiveClient*)
{
}

GstRTSPStatusCode AdjustPlay(GstRTSPClient* client, GstRTSPContext* context, GstRTSPTimeRange** range,
		GstSeekFlags* flags, gdouble* rate, GstClockTime* interval, gboolean* rateControl)
{
	auto* parent = GST_RTSP_CLIENT_CLASS(archive_client_parent_class);
	const auto result = parent->adjust_play_mode(client, context, range, flags, rate, interval, rateControl);
	auto* state = GetReplayState(context->media);
	if (result != GST_RTSP_STS_OK || !state)
		return result;
	GateUnnegotiatedTracks(context->media, **state);
	if ((*state)->immediate)
	{
		if (*rate != 1.0)
			return GST_RTSP_STS_OPTION_NOT_SUPPORTED;

		// Hold delivery until the new seek prerolls and the PLAY response is sent.
		if (!gst_rtsp_session_media_set_state(context->sessmedia, GST_STATE_PAUSED) ||
				!gst_rtsp_media_unsuspend(context->media))
			return GST_RTSP_STS_SERVICE_UNAVAILABLE;
		*flags = static_cast<GstSeekFlags>(*flags | GST_SEEK_FLAG_FLUSH);
	}
	ConfigureUdpPacing(context->media, *rateControl);
	return GST_RTSP_STS_OK;
}

void archive_client_class_init(ArchiveClientClass* klass)
{
	GST_RTSP_CLIENT_CLASS(klass)->adjust_play_mode = AdjustPlay;
}

struct ArchiveServer
{
	GstRTSPOnvifServer parent;
};
struct ArchiveServerClass
{
	GstRTSPOnvifServerClass parent;
};
G_DEFINE_TYPE(ArchiveServer, archive_server, GST_TYPE_RTSP_ONVIF_SERVER)

void archive_server_init(ArchiveServer*)
{
}

GstRTSPClient* CreateClient(GstRTSPServer* server)
{
	auto* client = GST_RTSP_CLIENT(g_object_new(archive_client_get_type(), nullptr));
	auto* sessions = gst_rtsp_server_get_session_pool(server);
	auto* mounts = gst_rtsp_server_get_mount_points(server);
	auto* auth = gst_rtsp_server_get_auth(server);
	auto* threads = gst_rtsp_server_get_thread_pool(server);
	gst_rtsp_client_set_session_pool(client, sessions);
	gst_rtsp_client_set_mount_points(client, mounts);
	gst_rtsp_client_set_auth(client, auth);
	gst_rtsp_client_set_thread_pool(client, threads);
	g_object_unref(sessions);
	g_object_unref(mounts);
	g_clear_object(&auth);
	g_object_unref(threads);
	return client;
}

void archive_server_class_init(ArchiveServerClass* klass)
{
	GST_RTSP_SERVER_CLASS(klass)->create_client = CreateClient;
}

struct ArchiveMediaFactory
{
	GstRTSPMediaFactory parent;
};
struct ArchiveMediaFactoryClass
{
	GstRTSPMediaFactoryClass parent;
};
G_DEFINE_TYPE(ArchiveMediaFactory, archive_media_factory, GST_TYPE_RTSP_MEDIA_FACTORY)

void archive_media_factory_init(ArchiveMediaFactory*)
{
}

GstElement* CreateMedia(GstRTSPMediaFactory* factory, const GstRTSPUrl*)
{
	const auto& tracks =
			*static_cast<const std::vector<std::string>*>(g_object_get_data(G_OBJECT(factory), "onvif-archive-tracks"));
	auto* root = gst_bin_new(nullptr);
	for (std::size_t index = 0; index < tracks.size(); ++index)
	{
		GError* error = nullptr;
		const auto description = tracks[index] + " ! queue";
		auto* track = gst_parse_bin_from_description(description.c_str(), TRUE, &error);
		if (error || !track)
		{
			g_clear_error(&error);
			if (track)
				gst_object_unref(track);
			gst_object_unref(root);
			return nullptr;
		}
		gst_object_set_name(GST_OBJECT(track), ("pay" + std::to_string(index)).c_str());
		gst_bin_add(GST_BIN(root), track);
	}
	return GST_ELEMENT(root);
}

void archive_media_factory_class_init(ArchiveMediaFactoryClass* klass)
{
	GST_RTSP_MEDIA_FACTORY_CLASS(klass)->create_element = CreateMedia;
}

} // namespace

GstRTSPMediaFactory* ArchiveFactory(const RecordingArchive::Entry& entry)
{
	const auto video = utility::media::ReadJpegSettings(entry.source.video);
	auto tracks = std::make_unique<std::vector<std::string>>();
	tracks->push_back(std::format(
			"videotestsrc ! video/x-raw,format=I420,width={},height={},framerate={}/1 ! timeoverlay ! "
			"jpegenc quality={} ! image/jpeg,sof-marker=0 ! rtpjpegpay pt=96 ! "
			"rtponviftimestamp name=archive_stamp ntp-offset=0 drop-out-of-segment=false",
			video.width, video.height, video.frameRate, utility::media::JpegQuality(video.quality)));
	if (entry.source.audio)
	{
		const auto& audio = *entry.source.audio;
		const auto rate = audio.get<unsigned>("SampleRate") * 1000;
		auto setup = utility::AudioSetupFactory().AudioSetup(audio.get<std::string>("Encoding"),
																												 audio.get<unsigned>("Bitrate") * 1000, rate);
		tracks->push_back(std::format("audiotestsrc ! audioconvert ! audioresample ! audio/x-raw,rate={} ! {} ! "
																	"{} pt={} ! rtponviftimestamp name=archive_audio_stamp "
											"ntp-offset=0 drop-out-of-segment=false",
																	rate, setup->Encoding(), setup->PayloadPluginName(),
																	setup->PayloadNum() < 96 ? setup->PayloadNum() : 97));
	}
	if (entry.source.metadata)
		tracks->push_back("appsrc name=recorded_metadata format=time stream-type=seekable "
											"caps=application/x-onvif-metadata ! rtponvifmetadatapay pt=107 ! rtponviftimestamp "
											"name=archive_metadata_stamp "
									"ntp-offset=0 drop-out-of-segment=false");
	auto* factory = GST_RTSP_MEDIA_FACTORY(g_object_new(archive_media_factory_get_type(), nullptr));
	g_object_set_data_full(
			G_OBJECT(factory), "onvif-archive-tracks", tracks.release(),
			+[](gpointer data) { delete static_cast<std::vector<std::string>*>(data); });
	// A rejected PLAY can leave the preroll pads blocked. Tear down the
	// synthetic pipeline directly so EOS delivery cannot stall the RTSP worker.
	gst_rtsp_media_factory_set_eos_shutdown(factory, FALSE);
	g_signal_connect_data(
			factory, "media-configure", G_CALLBACK((+[](GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer data) {
				const auto& token = *static_cast<const std::string*>(data);
				g_object_set_data_full(G_OBJECT(media), "onvif-archive-recording", g_strdup(token.c_str()), g_free);
				ConfigureReplayClock(media);
				ConfigureMetadata(media);
			})),
			new std::string(entry.token),
			+[](gpointer data, GClosure*) { delete static_cast<std::string*>(data); }, G_CONNECT_DEFAULT);
	return factory;
}

void AttachArchiveReplay(GstRTSPServer* server, Archive archive)
{
	g_signal_connect_data(
			server, "client-connected", G_CALLBACK((+[](GstRTSPServer*, GstRTSPClient* client, gpointer data) {
				g_signal_connect_data(
						client, "pre-play-request", G_CALLBACK(ReplayRange), new Archive(*static_cast<Archive*>(data)),
						+[](gpointer data, GClosure*) { delete static_cast<Archive*>(data); }, G_CONNECT_DEFAULT);
				g_signal_connect(client, "send-message",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, GstRTSPMessage*, gpointer) {
							if (context->method == GST_RTSP_PLAY)
								if (auto* state = GetReplayState(context->media))
								{
									std::scoped_lock lock((*state)->mutex);
									(*state)->pending.reset();
									(*state)->immediate = false;
								}
						})), nullptr);
			})),
			new Archive(std::move(archive)), +[](gpointer data, GClosure*) { delete static_cast<Archive*>(data); },
			G_CONNECT_DEFAULT);
}

GstRTSPServer* NewArchiveReplayServer()
{
	return GST_RTSP_SERVER(g_object_new(archive_server_get_type(), nullptr));
}
} // namespace osrv::rtsp
