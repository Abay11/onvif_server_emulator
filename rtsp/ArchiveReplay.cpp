#include "ArchiveReplay.h"
#include "ArchiveReplayDelivery.h"
#include "ForwardAudioPipeline.h"
#include "../utility/DateTime.hpp"
#include "../utility/VideoEncoding.h"

#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasesink.h>
#include <gst/rtsp/gstrtsprange.h>
#include <gst/sdp/gstsdpmessage.h>
#include <gst/rtsp-server/rtsp-onvif-client.h>
#include <gst/rtsp-server/rtsp-onvif-media.h>
#include <gst/rtsp-server/rtsp-onvif-server.h>

#include <atomic>

#include <algorithm>
#include <ctime>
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
	std::vector<ArchiveReplayOrder::TrackSelection> selections;
	ArchiveReplayDelivery delivery;
};

using State = std::shared_ptr<ReplayState>;

State* GetReplayState(GstRTSPMedia* media)
{
	return media ? static_cast<State*>(g_object_get_data(G_OBJECT(media), "onvif-archive-state")) : nullptr;
}

GstRTSPMedia* SessionMedia(GstRTSPContext* context)
{
	return context->sessmedia ? gst_rtsp_session_media_get_media(context->sessmedia) : nullptr;
}

struct TrackClock
{
	State state;
	bool video;
	std::optional<ReplayPosition> position;
	GstSegment segment{};
	std::optional<std::time_t> displayedSecond;

	void Flush()
	{
		std::scoped_lock lock(state->mutex);
		if (state->pending)
			position = state->pending;
	}

	void Render(GstPad* pad, GstBuffer* buffer)
	{
		if (!position || segment.format != GST_FORMAT_TIME)
			return;
		// Match rtponviftimestamp's signed conversion from presentation time to stream time.
		guint64 elapsed;
		const auto sign = gst_segment_to_stream_time_full(&segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer), &elapsed);
		if (!sign || (sign < 0 && elapsed > position->offset))
			return;
		const auto ntp = sign < 0 ? position->offset - elapsed : position->offset + elapsed;
		const auto second = static_cast<std::time_t>(ntp / GST_SECOND) -
				static_cast<std::time_t>(NtpEpoch / GST_SECOND);
		if (displayedSecond == second)
			return;
		const auto text = utility::datetime::FormatLocalTime(second, "%Y-%m-%d %H:%M:%S");
		if (text.empty())
			return;
		g_autoptr(GstElement) overlay = gst_pad_get_parent_element(pad);
		g_object_set(overlay, "text", text.c_str(), nullptr);
		displayedSecond = second;
	}
};

void ConfigureTrackClock(GstBin* branch, const State& state)
{
	g_autoptr(GstElement) stamp = gst_bin_get_by_name(branch, "archive_stamp");
	g_autoptr(GstElement) overlay = gst_bin_get_by_name(branch, "archive_time_overlay");
	auto clock = std::make_shared<TrackClock>(TrackClock{state, overlay != nullptr});
	if (overlay)
	{
		g_autoptr(GstPad) sink = gst_element_get_static_pad(overlay, "video_sink");
		gst_pad_add_probe(sink, static_cast<GstPadProbeType>(
				GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH | GST_PAD_PROBE_TYPE_BUFFER),
				+[](GstPad* pad, GstPadProbeInfo* info, gpointer data) {
					auto& clock = **static_cast<std::shared_ptr<TrackClock>*>(data);
					if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
						clock.Render(pad, GST_PAD_PROBE_INFO_BUFFER(info));
					else
					{
						auto* event = GST_PAD_PROBE_INFO_EVENT(info);
						if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
						{
							clock.Flush();
							gst_segment_init(&clock.segment, GST_FORMAT_UNDEFINED);
						}
						else if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
							gst_event_copy_segment(event, &clock.segment);
					}
					return GST_PAD_PROBE_OK;
				},
				new std::shared_ptr<TrackClock>(clock),
				+[](gpointer data) { delete static_cast<std::shared_ptr<TrackClock>*>(data); });
	}
	g_autoptr(GstPad) sink = gst_element_get_static_pad(stamp, "sink");
	gst_pad_add_probe(sink,
			static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH),
			+[](GstPad* pad, GstPadProbeInfo* info, gpointer data) {
				auto& clock = **static_cast<std::shared_ptr<TrackClock>*>(data);
				const auto type = GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info));
				if (type == GST_EVENT_FLUSH_STOP && !clock.video)
					clock.Flush();
				else if (type == GST_EVENT_SEGMENT)
				{
					const auto position = clock.position.value_or(ReplayPosition{});
					g_autoptr(GstElement) timestamp = gst_pad_get_parent_element(pad);
					g_object_set(timestamp, "cseq", position.sequence, nullptr);
					// Inject the selected absolute offset before the first packet of each segment.
					auto* event = gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
							gst_structure_new("GstOnvifTimestamp", "ntp-offset", G_TYPE_UINT64,
									position.offset, "discont", G_TYPE_BOOLEAN, TRUE, nullptr));
					gst_pad_send_event(pad, event);
				}
				return GST_PAD_PROBE_OK;
			},
			new std::shared_ptr<TrackClock>(std::move(clock)),
			+[](gpointer data) { delete static_cast<std::shared_ptr<TrackClock>*>(data); });
}

void ConfigureReplayClock(GstRTSPMedia* media)
{
	auto state = std::make_shared<ReplayState>();
	state->inactiveProbes.resize(gst_rtsp_media_n_streams(media));
	state->selections.resize(state->inactiveProbes.size());
	g_object_set_data_full(G_OBJECT(media), "onvif-archive-state", new State(state),
			+[](gpointer data) { delete static_cast<State*>(data); });
	g_autoptr(GstElement) root = gst_rtsp_media_get_element(media);
	for (std::size_t index = 0; index < state->selections.size(); ++index)
	{
		const auto name = std::format("pay{}", index);
		g_autoptr(GstElement) branch = gst_bin_get_by_name(GST_BIN(root), name.c_str());
		ConfigureTrackClock(GST_BIN(branch), state);
	}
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

using TrackTokens = std::vector<std::string>;

const TrackTokens* ReplayTracks(GstRTSPMedia* media)
{
	return media ? static_cast<const TrackTokens*>(g_object_get_data(G_OBJECT(media), "onvif-archive-track-tokens")) : nullptr;
}

void SetVideoDescriptor(GstRTSPMedia* media, const RecordingArchive::Source& source)
{
	const auto video = utility::media::ReadJpegSettings(source.video);
	g_autoptr(GstElement) pipeline = gst_rtsp_media_get_element(media);
	g_autoptr(GstElement) filter = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "archive_video_caps");
	g_autoptr(GstElement) encoder = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "archive_video_encoder");
	if (!filter || !encoder)
		return;
	g_autoptr(GstCaps) caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420",
		"width", G_TYPE_INT, video.width, "height", G_TYPE_INT, video.height, "framerate", GST_TYPE_FRACTION,
		video.frameRate, 1, nullptr);
	g_object_set(filter, "caps", caps, nullptr);
	g_object_set(encoder, "quality", utility::media::JpegQuality(video.quality), nullptr);
}

void SetAudioDescriptor(GstRTSPMedia* media, const RecordingArchive::Source& source)
{
	g_autoptr(GstElement) pipeline = gst_rtsp_media_get_element(media);
	g_autoptr(GstElement) encoder = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "archive_audio_encoder");
	if (encoder && source.audio)
		g_object_set(encoder, "bitrate", utility::media::ResolveAudioFormat(*source.audio).bitrate * 1000, nullptr);
}

GstRTSPStatusCode ReplaySetup(GstRTSPClient*, GstRTSPContext* context, gpointer data)
{
	const auto* tokens = ReplayTracks(context->media);
	if (!tokens)
		return GST_RTSP_STS_OK;
	const auto* token = static_cast<const char*>(g_object_get_data(G_OBJECT(context->media), "onvif-archive-recording"));
	const auto& archive = *static_cast<Archive*>(data);
	const auto current = archive->Recording(token);
	const auto index = context->stream ? gst_rtsp_stream_get_index(context->stream) : 0;
	return current && index < tokens->size() && current->tracks.contains(tokens->at(index)) ?
		GST_RTSP_STS_OK : GST_RTSP_STS_NOT_FOUND;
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

	const auto* tracks = ReplayTracks(context->media);
	if (!tracks)
		return GST_RTSP_STS_NOT_FOUND;
	std::vector<std::vector<RecordingArchive::Span>> coverage;
	coverage.resize(tracks->size());
	auto first = Time::max();
	for (std::size_t index = 0; index < tracks->size(); ++index)
	{
		if (!context->sessmedia || !gst_rtsp_session_media_get_transport(context->sessmedia, index))
			continue;
		const auto track = entry->tracks.find(tracks->at(index));
		if (track == entry->tracks.end())
			return GST_RTSP_STS_NOT_FOUND;
		coverage[index] = view.Coverage(*entry, track->second);
		if (!coverage[index].empty())
			first = std::min(first, coverage[index].front().start);
	}
	if (first == Time::max())
		return GST_RTSP_STS_INVALID_RANGE;
	Time start = first;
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

	Time begin = Time::max();
	for (const auto& spans : coverage)
		for (const auto& interval : spans)
			if (interval.end > start)
			{
				begin = std::min(begin, std::max(interval.start, start));
				break;
			}
	if (begin < stop)
	{
		auto end = stop;
		std::vector<std::optional<RecordingArchive::Span>> selectedSpans(tracks->size());
		for (std::size_t index = 0; index < tracks->size(); ++index)
			for (const auto& interval : coverage[index])
			{
				if (interval.start > begin)
				{
					end = std::min(end, interval.start);
					break;
				}
				if (!interval.Contains(begin))
					continue;
				selectedSpans[index] = interval;
				end = std::min(end, interval.end);
				const auto& track = entry->tracks.at(tracks->at(index));
				const auto selected = std::ranges::find_if(track.history, [&](const auto& span) {
					const auto valid = view.AvailableSpan(*entry, span);
					return valid && valid->Contains(begin);
				});
				if (selected != track.history.end())
				{
					if (track.type == "Video")
						SetVideoDescriptor(context->media, *selected->source);
					else if (track.type == "Audio")
						SetAudioDescriptor(context->media, *selected->source);
					for (auto next = std::next(selected); next != track.history.end(); ++next)
						if (*next->source != *selected->source)
						{
							end = std::min(end, next->start);
							break;
						}
				}
				break;
			}
		if (end <= begin)
			return GST_RTSP_STS_INVALID_RANGE;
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
		std::vector<ArchiveReplayOrder::TrackSelection> selections;
		for (const auto& span : selectedSpans)
			selections.push_back({span.has_value(), span && !span->open && span->end == end});
		std::scoped_lock lock(state.mutex);
		state.pending = position;
		state.immediate = immediate;
		state.selections = std::move(selections);
		return GST_RTSP_STS_OK;
	}
	return GST_RTSP_STS_INVALID_RANGE;
}

void GateUnnegotiatedTracks(GstRTSPMedia* media, ReplayState& state, bool rateControl)
{
	for (guint index = 0; index < state.inactiveProbes.size(); ++index)
	{
		auto* stream = gst_rtsp_media_get_stream(media, index);
		auto& probe = state.inactiveProbes[index];
		const bool enabled = gst_rtsp_stream_is_complete(stream) && (!rateControl || state.selections[index].available);
		if (enabled == (probe == 0))
			continue;
		auto* source = gst_rtsp_stream_get_srcpad(stream);
		auto* peer = gst_pad_get_peer(source);
		if (!peer)
		{
			gst_object_unref(source);
			continue;
		}
		auto* rtpbin = gst_pad_get_parent_element(peer);
		const auto name = std::format("send_rtp_src_{}", index);
		auto* pad = gst_element_get_static_pad(rtpbin, name.c_str());
		gst_object_unref(rtpbin);
		gst_object_unref(peer);
		gst_object_unref(source);
		if (!pad)
			continue;
		if (enabled)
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

void ConfigurePausePreroll(GstRTSPMedia* media, bool pausing)
{
	auto* stream = gst_rtsp_media_get_stream(media, 0);
	g_autoptr(GstBin) bin = gst_rtsp_stream_get_joined_bin(stream);
	g_autoptr(GstIterator) sinks = gst_bin_iterate_sinks(bin);
	GValue item = G_VALUE_INIT;
	while (gst_iterator_next(sinks, &item) == GST_ITERATOR_OK)
	{
		auto* sink = GST_ELEMENT(g_value_get_object(&item));
		if (GST_IS_BASE_SINK(sink))
		{
			constexpr auto key = "archive-restore-async";
			if (pausing && gst_base_sink_is_async_enabled(GST_BASE_SINK(sink)))
			{
				g_object_set_data(G_OBJECT(sink), key, GINT_TO_POINTER(TRUE));
				gst_base_sink_set_async_enabled(GST_BASE_SINK(sink), FALSE);
			}
			else if (!pausing && g_object_steal_data(G_OBJECT(sink), key))
				gst_base_sink_set_async_enabled(GST_BASE_SINK(sink), TRUE);
		}
		g_value_unset(&item);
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
	auto* configured = GetReplayState(context->media);
	if (result != GST_RTSP_STS_OK || !configured)
		return result;
	auto& state = **configured;
	if (state.immediate && *rate != 1.0)
		return GST_RTSP_STS_OPTION_NOT_SUPPORTED;

	const bool coordinating = state.delivery.Coordinating();
	const bool playing = gst_rtsp_session_media_get_rtsp_state(context->sessmedia) == GST_RTSP_STATE_PLAYING;
	if (state.immediate || (playing && (!*rateControl || coordinating)))
	{
		// Hold delivery until the new seek prerolls and the PLAY response is sent.
		state.delivery.Cancel();
		// During ordered delivery the native sinks do not receive media to
		// satisfy an async pause. Re-enable their preroll for the flushing seek.
		if (coordinating)
			ConfigurePausePreroll(context->media, true);
		const bool paused = gst_rtsp_session_media_set_state(context->sessmedia, GST_STATE_PAUSED);
		if (coordinating)
			ConfigurePausePreroll(context->media, false);
		if (!paused || !gst_rtsp_media_unsuspend(context->media))
			return GST_RTSP_STS_SERVICE_UNAVAILABLE;
		*flags = static_cast<GstSeekFlags>(*flags | GST_SEEK_FLAG_FLUSH);
	}
	if (!*rateControl)
	{
		*flags = static_cast<GstSeekFlags>(*flags | GST_SEEK_FLAG_FLUSH);
		if (!state.delivery.Prepare(context, state.selections, state.pending.value_or(ReplayPosition{}).sequence))
			return GST_RTSP_STS_SERVICE_UNAVAILABLE;
	}
	else
		state.delivery.PassThrough();
	GateUnnegotiatedTracks(context->media, state, *rateControl);
	gst_rtsp_media_set_stop_on_disconnect(context->media, !*rateControl);
	ConfigureUdpPacing(context->media, *rateControl);
	return GST_RTSP_STS_OK;
}

GstRTSPStatusCode AdjustPlayResponse(GstRTSPClient* client, GstRTSPContext* context)
{
	auto* parent = GST_RTSP_CLIENT_CLASS(archive_client_parent_class);
	const auto result = parent->adjust_play_response ? parent->adjust_play_response(client, context) : GST_RTSP_STS_OK;
	const auto* state = GetReplayState(context->media);
	gchar* header = nullptr;
	if (result != GST_RTSP_STS_OK || !state || !(*state)->delivery.Coordinating() ||
			gst_rtsp_message_get_header(context->response, GST_RTSP_HDR_RTP_INFO, &header, 0) != GST_RTSP_OK)
		return result;

	// When an existing transport prerolls on a GAP, its first staged RTP
	// packet is more precise than the payloader statistics in RTP-Info.
	std::string info(header);
	for (guint index = 0; index < gst_rtsp_media_n_streams(context->media); ++index)
	{
		const auto first = (*state)->delivery.FirstPacket(index);
		if (!first)
			continue;
		auto* transport = gst_rtsp_session_media_get_transport(context->sessmedia, index);
		g_autofree gchar* url = gst_rtsp_url_get_request_uri(gst_rtsp_stream_transport_get_url(transport));
		const auto field = std::format("url={};", url);
		const auto start = info.find(field);
		if (start == std::string::npos)
			continue;
		const auto end = info.find(',', start);
		info.replace(start, end == std::string::npos ? std::string::npos : end - start,
				std::format("{}seq={};rtptime={}", field, first->sequence, first->timestamp));
	}
	gst_rtsp_message_remove_header(context->response, GST_RTSP_HDR_RTP_INFO, 0);
	gst_rtsp_message_add_header(context->response, GST_RTSP_HDR_RTP_INFO, info.c_str());
	return result;
}

void archive_client_class_init(ArchiveClientClass* klass)
{
	GST_RTSP_CLIENT_CLASS(klass)->adjust_play_mode = AdjustPlay;
	GST_RTSP_CLIENT_CLASS(klass)->adjust_play_response = AdjustPlayResponse;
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

struct ArchiveMedia
{
	GstRTSPOnvifMedia parent;
};
struct ArchiveMediaClass
{
	GstRTSPOnvifMediaClass parent;
};
G_DEFINE_TYPE(ArchiveMedia, archive_media, GST_TYPE_RTSP_ONVIF_MEDIA)
void archive_media_init(ArchiveMedia*) {}

gboolean SetupSdp(GstRTSPMedia* media, GstSDPMessage* sdp, GstSDPInfo* info)
{
	if (!GST_RTSP_MEDIA_CLASS(archive_media_parent_class)->setup_sdp(media, sdp, info))
		return FALSE;
	const auto* tokens = ReplayTracks(media);
	if (tokens)
		for (guint index = 0; index < tokens->size() && index < gst_sdp_message_medias_len(sdp); ++index)
		{
			auto* description = const_cast<GstSDPMedia*>(gst_sdp_message_get_media(sdp, index));
			gst_sdp_media_add_attribute(description, "x-onvif-track", tokens->at(index).c_str());
		}
	return TRUE;
}

void archive_media_class_init(ArchiveMediaClass* klass)
{
	auto* mediaClass = GST_RTSP_MEDIA_CLASS(klass);
	mediaClass->setup_sdp = SetupSdp;
	mediaClass->handle_message = +[](GstRTSPMedia* media, GstMessage* message) {
		if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
			if (auto* state = GetReplayState(media))
				(*state)->delivery.Cancel();
		return GST_RTSP_MEDIA_CLASS(archive_media_parent_class)->handle_message(media, message);
	};
	mediaClass->setup_rtpbin = +[](GstRTSPMedia* media, GstElement* rtpbin) -> gboolean {
		auto* parent = GST_RTSP_MEDIA_CLASS(archive_media_parent_class);
		if (parent->setup_rtpbin && !parent->setup_rtpbin(media, rtpbin))
			return FALSE;
		if (auto* state = GetReplayState(media))
			(*state)->delivery.WatchRtpBin(rtpbin);
		return TRUE;
	};
}

struct FactoryData
{
	Archive archive;
	std::string recording;
};

std::string TrackPipeline(const std::string& type, const RecordingArchive::Source& source)
{
	if (type == "Video" && !source.video.empty())
	{
		const auto video = utility::media::ReadJpegSettings(source.video);
		return std::format(
			"videotestsrc ! capsfilter name=archive_video_caps caps=video/x-raw,format=I420,width={},height={},"
			"framerate={}/1 ! textoverlay name=archive_time_overlay font-desc=\"DejaVu Sans Mono 20\" "
			"halignment=left valignment=top xpad=4 ypad=4 shaded-background=true ! "
			"jpegenc name=archive_video_encoder quality={} ! image/jpeg,sof-marker=0 ! "
			"rtpjpegpay pt=96 ! rtponviftimestamp name=archive_stamp ntp-offset=0 drop-out-of-segment=false",
			video.width, video.height, video.frameRate, utility::media::JpegQuality(video.quality));
	}
	if (type == "Audio" && source.audio)
	{
		const auto& format = utility::media::ResolveAudioFormat(*source.audio);
		auto branch = std::format("audiotestsrc ! audioconvert ! audioresample ! audio/x-raw,rate={},channels=1 ! ",
			format.sampleRate * 1000);
		if (format.variant == "PCMU")
			branch += "mulawenc ! rtppcmupay pt=0 ";
		else if (format.variant == "PCMA")
			branch += "alawenc ! rtppcmapay pt=8 ";
		else if (format.variant == "AAC")
			branch += std::format("avenc_aac name=archive_audio_encoder bitrate={} ! rtpmp4apay pt=97 ",
				format.bitrate * 1000);
		else
			branch += G726RtpBranch(format, "archive_g726_payloader");
		return branch + "! rtponviftimestamp name=archive_stamp ntp-offset=0 drop-out-of-segment=false";
	}
	if (type == "Metadata" && source.metadata)
		return "appsrc name=recorded_metadata format=time stream-type=seekable caps=application/x-onvif-metadata ! "
			"rtponvifmetadatapay pt=107 ! rtponviftimestamp name=archive_stamp ntp-offset=0 drop-out-of-segment=false";
	return {};
}

GstElement* CreateMedia(GstRTSPMediaFactory* factory, const GstRTSPUrl*)
{
	const auto& data = *static_cast<const FactoryData*>(g_object_get_data(G_OBJECT(factory), "onvif-archive-factory"));
	const auto entry = data.archive->Recording(data.recording);
	if (!entry)
		return nullptr;
	auto* root = gst_bin_new(nullptr);
	auto tokens = std::make_unique<TrackTokens>();
	static constexpr std::string_view types[] = {"Video", "Audio", "Metadata"};
	for (const auto type : types)
		for (const auto& [token, track] : entry->tracks)
		{
			if (track.type != type)
				continue;
			try
			{
				const auto& source = track.history.empty() ? entry->source : *track.history.front().source;
				const auto pipeline = TrackPipeline(track.type, source);
				if (pipeline.empty())
					continue;
				GError* error = nullptr;
				// Expose only the RTP output. A ghost text sink would make textoverlay wait for a text stream.
				auto* bin = gst_parse_bin_from_description((pipeline + " ! queue name=archive_output").c_str(), FALSE, &error);
				if (error || !bin)
				{
					g_clear_error(&error);
					if (bin)
						gst_object_unref(bin);
					continue;
				}
				g_autoptr(GstElement) output = gst_bin_get_by_name(GST_BIN(bin), "archive_output");
				g_autoptr(GstPad) outputPad = gst_element_get_static_pad(output, "src");
				gst_element_add_pad(bin, gst_ghost_pad_new("src", outputPad));
				gst_object_set_name(GST_OBJECT(bin), ("pay" + std::to_string(tokens->size())).c_str());
				gst_bin_add(GST_BIN(root), bin);
				if (track.type == "Audio" && source.audio)
				{
					const auto& format = utility::media::ResolveAudioFormat(*source.audio);
					if (format.variant == "G726")
						g_object_set_data(G_OBJECT(root), "archive-rfc3551-bits", GUINT_TO_POINTER(format.bitrate / 8));
				}
				tokens->push_back(token);
			}
			catch (const std::exception&)
			{
				// Archives can contain audio saved by earlier versions without a playable descriptor.
			}
		}
	if (tokens->empty())
	{
		gst_object_unref(root);
		return nullptr;
	}
	g_object_set_data_full(G_OBJECT(root), "onvif-archive-track-tokens", tokens.release(),
		+[](gpointer data) { delete static_cast<TrackTokens*>(data); });
	return GST_ELEMENT(root);
}

void archive_media_factory_class_init(ArchiveMediaFactoryClass* klass)
{
	GST_RTSP_MEDIA_FACTORY_CLASS(klass)->create_element = CreateMedia;
}

} // namespace

GstRTSPMediaFactory* ArchiveFactory(Archive archive, std::string recording)
{
	auto* factory = GST_RTSP_MEDIA_FACTORY(g_object_new(archive_media_factory_get_type(), nullptr));
	g_object_set_data_full(G_OBJECT(factory), "onvif-archive-factory",
		new FactoryData{std::move(archive), std::move(recording)}, +[](gpointer data) { delete static_cast<FactoryData*>(data); });
	gst_rtsp_media_factory_set_media_gtype(factory, archive_media_get_type());
	gst_rtsp_media_factory_set_eos_shutdown(factory, FALSE);
	g_signal_connect(factory, "media-configure", G_CALLBACK((+[](GstRTSPMediaFactory* factory, GstRTSPMedia* media, gpointer) {
		const auto& data = *static_cast<const FactoryData*>(g_object_get_data(G_OBJECT(factory), "onvif-archive-factory"));
		g_object_set_data_full(G_OBJECT(media), "onvif-archive-recording", g_strdup(data.recording.c_str()), g_free);
		g_autoptr(GstElement) element = gst_rtsp_media_get_element(media);
		auto* tokens = g_object_steal_data(G_OBJECT(element), "onvif-archive-track-tokens");
		g_object_set_data_full(G_OBJECT(media), "onvif-archive-track-tokens", tokens,
			+[](gpointer data) { delete static_cast<TrackTokens*>(data); });
		ConfigureReplayClock(media);
		ConfigureMetadata(media);
		g_signal_connect(media, "target-state", G_CALLBACK((+[](GstRTSPMedia* media, GstState target, gpointer) {
			if (target < GST_STATE_PLAYING)
				if (auto* state = GetReplayState(media))
					(*state)->delivery.Cancel();
		})), nullptr);
		if (const auto bits = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(element), "archive-rfc3551-bits")))
			AttachRfc3551Packing(media, bits);
	})), nullptr);
	return factory;
}

void AttachArchiveReplay(GstRTSPServer* server, Archive archive)
{
	g_signal_connect_data(
			server, "client-connected", G_CALLBACK((+[](GstRTSPServer*, GstRTSPClient* client, gpointer data) {
				g_signal_connect_data(
						client, "pre-setup-request", G_CALLBACK(ReplaySetup), new Archive(*static_cast<Archive*>(data)),
						+[](gpointer data, GClosure*) { delete static_cast<Archive*>(data); }, G_CONNECT_DEFAULT);
				g_signal_connect(client, "setup-request",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, gpointer) {
							if (auto* state = GetReplayState(context->media); state && context->trans)
								(*state)->delivery.WatchTransport(context->trans);
						})), nullptr);
				g_signal_connect_data(
						client, "pre-play-request", G_CALLBACK(ReplayRange), new Archive(*static_cast<Archive*>(data)),
						+[](gpointer data, GClosure*) { delete static_cast<Archive*>(data); }, G_CONNECT_DEFAULT);
				g_signal_connect(client, "play-request",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, gpointer) {
							if (auto* state = GetReplayState(context->media))
								(*state)->delivery.Start();
						})), nullptr);
				g_signal_connect(client, "pre-pause-request",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, gpointer) {
							auto* media = SessionMedia(context);
							if (auto* state = GetReplayState(media); state && (*state)->delivery.Coordinating() &&
									gst_rtsp_session_media_get_rtsp_state(context->sessmedia) == GST_RTSP_STATE_PLAYING)
							{
								(*state)->delivery.Cancel();
								ConfigurePausePreroll(media, true);
							}
							return GST_RTSP_STS_OK;
						})), nullptr);
				g_signal_connect(client, "pause-request",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, gpointer) {
							auto* media = SessionMedia(context);
							if (auto* state = GetReplayState(media); state && (*state)->delivery.Coordinating())
								ConfigurePausePreroll(media, false);
						})), nullptr);
				g_signal_connect(client, "teardown-request",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, gpointer) {
							if (auto* state = GetReplayState(SessionMedia(context)))
								(*state)->delivery.Cancel();
						})), nullptr);
				g_signal_connect(client, "send-message",
						G_CALLBACK((+[](GstRTSPClient*, GstRTSPContext* context, GstRTSPMessage* message, gpointer) {
							if (context->method == GST_RTSP_PLAY)
								if (auto* state = GetReplayState(context->media))
								{
									GstRTSPStatusCode code;
									if (gst_rtsp_message_parse_response(message, &code, nullptr, nullptr) == GST_RTSP_OK &&
											code != GST_RTSP_STS_OK)
										(*state)->delivery.Cancel(true);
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
