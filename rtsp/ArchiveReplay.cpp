#include "ArchiveReplay.h"
#include "../utility/AudioSourceReader.h"
#include "../utility/VideoEncoding.h"

#include <gst/app/gstappsrc.h>
#include <gst/rtsp/gstrtsprange.h>

#include <atomic>

#include <algorithm>
#include <format>

namespace osrv::rtsp
{
namespace
{
constexpr std::uint64_t NtpEpoch = 2208988800ULL * GST_SECOND;
using Nano = std::chrono::nanoseconds;
using Time = RecordingArchive::Time;
using Archive = std::shared_ptr<RecordingArchive>;

constexpr const char* TimestampElements[] = {"archive_stamp", "archive_audio_stamp", "archive_metadata_stamp"};

struct ReplayClock
{
	explicit ReplayClock(GstClockTime start) : offset(start) {}

	std::atomic<GstClockTime> offset;
	std::atomic<guint> sequence = 0;
};

using Clock = std::shared_ptr<ReplayClock>;

void ConfigureReplayClock(GstRTSPMedia* media, GstClockTime initialOffset)
{
	auto clock = std::make_shared<ReplayClock>(initialOffset);
	g_object_set_data_full(G_OBJECT(media), "onvif-archive-clock", new Clock(clock),
			+[](gpointer data) { delete static_cast<Clock*>(data); });
	auto* root = gst_rtsp_media_get_element(media);
	for (const auto* name : TimestampElements)
		if (auto* stamp = gst_bin_get_by_name_recurse_up(GST_BIN(root), name))
		{
			auto* sink = gst_element_get_static_pad(stamp, "sink");
			gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
					+[](GstPad* pad, GstPadProbeInfo* info, gpointer data) {
						if (GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info)) == GST_EVENT_SEGMENT)
						{
							const auto& clock = **static_cast<Clock*>(data);
							auto* timestamp = gst_pad_get_parent_element(pad);
							g_object_set(timestamp, "cseq", clock.sequence.load(), nullptr);
							gst_object_unref(timestamp);
							// The element reads its ntp-offset property at startup. Inject the
							// new absolute offset before the first packet of each seek segment.
							auto* event = gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
									gst_structure_new("GstOnvifTimestamp", "ntp-offset", G_TYPE_UINT64,
											clock.offset.load(), "discont", G_TYPE_BOOLEAN, TRUE, nullptr));
							gst_pad_send_event(pad, event);
						}
						return GST_PAD_PROBE_OK;
					},
					new Clock(clock), +[](gpointer data) { delete static_cast<Clock*>(data); });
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
		auto& clock = **static_cast<Clock*>(g_object_get_data(G_OBJECT(context->media), "onvif-archive-clock"));
		clock.offset.store(std::chrono::duration_cast<Nano>(begin.time_since_epoch()).count() + NtpEpoch);
		if (gst_rtsp_message_get_header(context->request, GST_RTSP_HDR_CSEQ, &value, 0) == GST_RTSP_OK)
			clock.sequence.store(static_cast<guint>(g_ascii_strtoull(value, nullptr, 10) & 0xff));
		return GST_RTSP_STS_OK;
	}
	return GST_RTSP_STS_INVALID_RANGE;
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
				ConfigureReplayClock(media, NtpEpoch);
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
			})),
			new Archive(std::move(archive)), +[](gpointer data, GClosure*) { delete static_cast<Archive*>(data); },
			G_CONNECT_DEFAULT);
}
} // namespace osrv::rtsp
