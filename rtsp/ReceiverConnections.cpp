#include "ReceiverConnections.h"
#include "../Logger.h"
#include "../onvif_services/receiver_service.h"
#include "../utility/ForwardAudio.h"
#include "../utility/VideoEncoding.h"

#include <gst/gst.h>
#include <gst/rtsp/gstrtsptransport.h>
#include <gst/sdp/gstsdpmessage.h>

#include <algorithm>
#include <charconv>
#include <memory>
#include <ranges>

namespace osrv::rtsp
{
namespace
{
using Archive = RecordingArchive;
using Record = Archive::ReceiverRecord;
using Clock = Archive::Steady;
using namespace std::chrono_literals;

constexpr auto PollInterval = 100ms;
constexpr auto StreamTimeout = 5s;
constexpr auto ConnectTimeout = 8s;

struct Sample
{
	Archive::Source source;
	Clock::time_point last;
};

std::optional<Archive::Tree> AudioFormat(const GstStructure* caps)
{
	const auto* encoding = gst_structure_get_string(caps, "encoding-name");
	int rate = 0;
	if (!encoding || !gst_structure_get_int(caps, "clock-rate", &rate))
		return {};
	const auto format = std::ranges::find_if(utility::media::ForwardAudioFormats, [&](const auto& candidate) {
		return candidate.sampleRate * 1000 == rate && (candidate.rtpEncoding == encoding ||
			(candidate.variant == "AAC" && std::string_view(encoding) == "MPEG4-GENERIC"));
	});
	if (format == utility::media::ForwardAudioFormats.end())
		return {};
	Archive::Tree audio;
	audio.put("Encoding", format->media2Encoding);
	audio.put("WireVariant", format->variant);
	audio.put("Bitrate", format->bitrate);
	audio.put("SampleRate", format->sampleRate);
	return audio;
}

struct Connection
{
	struct Sink
	{
		Connection& connection;
		Archive::Source source;
		bool video;
	};

	explicit Connection(Record input) : receiver(std::move(input)) {}
	~Connection() { Reset(); }

	void Reset()
	{
		if (pipeline)
		{
			gst_element_set_state(pipeline, GST_STATE_NULL);
			gst_object_unref(bus);
			gst_object_unref(pipeline);
			pipeline = nullptr;
		}
		std::lock_guard lock(mutex);
		samples.clear();
		tags.clear();
	}

	static void OnSample(GstElement*, GstBuffer*, GstPad* pad, gpointer data) noexcept
	{
		try
		{
			auto& sink = *static_cast<Sink*>(data);
			auto source = sink.source;
			if (sink.video)
			{
				auto caps = std::unique_ptr<GstCaps, decltype(&gst_caps_unref)>(gst_pad_get_current_caps(pad), gst_caps_unref);
				if (!caps)
					return;
				const auto* values = gst_caps_get_structure(caps.get(), 0);
				int width = 0, height = 0, numerator = 0, denominator = 1;
				if (!gst_structure_get_int(values, "width", &width) || !gst_structure_get_int(values, "height", &height))
					return;
				gst_structure_get_fraction(values, "framerate", &numerator, &denominator);
				const auto dimension = [](int value) {
					return std::clamp(value / 8 * 8, 8, utility::media::MaxRtpJpegDimension);
				};
				source.video.put("Encoding", utility::media::VideoEncoding);
				source.video.put("Resolution.Width", dimension(width));
				source.video.put("Resolution.Height", dimension(height));
				source.video.put("RateControl.FrameRateLimit", std::clamp(
					numerator > 0 && denominator > 0 ? numerator / denominator : 25, 1, utility::media::MaxJpegFrameRate));
				source.video.put("Quality", 5);
			}
			auto& connection = sink.connection;
			std::lock_guard lock(connection.mutex);
			const auto tag = source.tag;
			connection.samples.insert_or_assign(tag, Sample{std::move(source), Clock::now()});
		}
		catch (const std::exception&)
		{
			// A malformed input sample cannot publish archive state.
		}
	}

	static void OnSdp(GstElement*, GstSDPMessage* sdp, gpointer data)
	{
		auto& connection = *static_cast<Connection*>(data);
		std::lock_guard lock(connection.mutex);
		for (guint index = 0; index < gst_sdp_message_medias_len(sdp); ++index)
		{
			const auto* media = gst_sdp_message_get_media(sdp, index);
			const auto* control = gst_sdp_media_get_attribute_val(media, "control");
			connection.tags[index] = control && *control ? control : std::to_string(index);
		}
	}

	static void OnPad(GstElement*, GstPad* pad, gpointer data) noexcept
	{
		try
		{
			static_cast<Connection*>(data)->AddPad(pad);
		}
		catch (const std::exception&)
		{
			// The worker times out if the negotiated media cannot be consumed.
		}
	}

	void AddPad(GstPad* pad)
	{
		auto caps = std::unique_ptr<GstCaps, decltype(&gst_caps_unref)>(gst_pad_get_current_caps(pad), gst_caps_unref);
		if (!caps || gst_caps_is_empty(caps.get()))
			return;
		const auto* values = gst_caps_get_structure(caps.get(), 0);
		const auto* name = gst_structure_get_string(values, "encoding-name");
		const std::string_view encoding = name ? name : "";
		std::string launch;
		if (encoding == "JPEG")
			launch = "rtpjpegdepay ! jpegdec ! ";
		else if (encoding == "H264")
			launch = "rtph264depay ! avdec_h264 ! ";
		else if (encoding == "H265")
			launch = "rtph265depay ! avdec_h265 ! ";
		const bool video = !launch.empty();
		Archive::Source source;
		source.name = "Receiver " + receiver.token;
		source.profile = receiver.token;
		source.address = ReceiverPublicUri(receiver.configuration.uri);
		source.audio = AudioFormat(values);
		source.metadata = encoding == "VND.ONVIF.METADATA";
		if (video)
			source.videoSource = receiver.token;

		source.tag = GST_PAD_NAME(pad);
		constexpr std::string_view prefix = "recv_rtp_src_";
		if (source.tag.starts_with(prefix))
		{
			unsigned index = 0;
			const auto* start = source.tag.data() + prefix.size();
			if (std::from_chars(start, source.tag.data() + source.tag.size(), index).ec == std::errc{})
			{
				std::lock_guard lock(mutex);
				const auto it = tags.find(index);
				if (it != tags.end())
					source.tag = it->second;
			}
		}

		launch += "fakesink name=input sync=false async=false signal-handoffs=true";
		auto* branch = gst_parse_bin_from_description(launch.c_str(), TRUE, nullptr);
		if (!branch)
			return;
		auto* sink = gst_bin_get_by_name(GST_BIN(branch), "input");
		if (!sink)
		{
			gst_object_unref(branch);
			return;
		}
		if (video || source.audio || source.metadata)
			g_signal_connect_data(sink, "handoff", G_CALLBACK(OnSample), new Sink{*this, std::move(source), video},
				+[](gpointer data, GClosure*) { delete static_cast<Sink*>(data); }, G_CONNECT_DEFAULT);
		gst_object_unref(sink);
		if (!gst_bin_add(GST_BIN(pipeline), branch))
		{
			gst_object_unref(branch);
			return;
		}
		auto* input = gst_element_get_static_pad(branch, "sink");
		const bool linked = input && gst_pad_link(pad, input) == GST_PAD_LINK_OK;
		if (input)
			gst_object_unref(input);
		if (!linked || !gst_element_sync_state_with_parent(branch))
			gst_bin_remove(GST_BIN(pipeline), branch);
	}

	bool Start()
	{
		pipeline = gst_pipeline_new(nullptr);
		bus = gst_element_get_bus(pipeline);
		auto* source = gst_element_factory_make("rtspsrc", nullptr);
		if (!source)
			return false;
		const auto& config = receiver.configuration;
		const auto uri = ReceiverGstreamerUri(config.uri, config.transport);
		const auto parsed = std::unique_ptr<GUri, decltype(&g_uri_unref)>(
			g_uri_parse(uri.c_str(), static_cast<GUriFlags>(G_URI_FLAGS_ENCODED | G_URI_FLAGS_HAS_PASSWORD), nullptr), g_uri_unref);
		if (!parsed)
		{
			gst_object_unref(source);
			return false;
		}
		const auto location = std::unique_ptr<gchar, decltype(&g_free)>(
			g_uri_to_string_partial(parsed.get(), G_URI_HIDE_USERINFO), g_free);
		const auto username = std::unique_ptr<gchar, decltype(&g_free)>(
			g_uri_get_user(parsed.get()) ? g_uri_unescape_string(g_uri_get_user(parsed.get()), nullptr) : nullptr, g_free);
		const auto password = std::unique_ptr<gchar, decltype(&g_free)>(
			g_uri_get_password(parsed.get()) ? g_uri_unescape_string(g_uri_get_password(parsed.get()), nullptr) : nullptr,
			g_free);
		const auto protocol = config.transport == "UDP" ? GST_RTSP_LOWER_TRANS_UDP : GST_RTSP_LOWER_TRANS_TCP;
		g_object_set(source, "location", location.get(), "protocols", protocol, "tcp-timeout", guint64{3000000},
			"timeout", guint64{0}, "teardown-timeout", guint64{0}, "latency", guint{100}, "ignore-x-server-reply", TRUE,
			"user-id", username.get(), "user-pw", password.get(), nullptr);
		g_signal_connect(source, "on-sdp", G_CALLBACK(OnSdp), this);
		g_signal_connect(source, "pad-added", G_CALLBACK(OnPad), this);
		gst_bin_add(GST_BIN(pipeline), source);
		started = Clock::now();
		return gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
	}

	std::vector<Archive::Source> ActiveStreams(Clock::time_point now)
	{
		std::lock_guard lock(mutex);
		std::vector<Archive::Source> result;
		for (const auto& [_, sample] : samples)
			if (now - sample.last < StreamTimeout)
				result.push_back(sample.source);
		return result;
	}

	Record receiver;
	GstElement* pipeline = nullptr;
	GstBus* bus = nullptr;
	std::mutex mutex;
	std::map<unsigned, std::string> tags;
	std::map<std::string, Sample> samples;
	Clock::time_point started{}, retry{};
	std::chrono::seconds backoff = 1s;
};

void Run(std::stop_token stop, const std::shared_ptr<Archive>& archive, const ILogger& logger)
{
	std::map<std::string, std::unique_ptr<Connection>> connections;
	std::condition_variable_any wake;
	std::mutex mutex;
	while (!stop.stop_requested())
	{
		try
		{
			const auto receivers = archive->Receivers();
			for (auto it = connections.begin(); it != connections.end();)
			{
				const auto receiver = std::ranges::find(receivers, it->first, &Record::token);
				if (receiver == receivers.end() || receiver->revision != it->second->receiver.revision)
					it = connections.erase(it);
				else
					++it;
			}
			for (const auto& receiver : receivers)
			{
				const auto& config = receiver.configuration;
				const auto publish = [&](std::vector<Archive::Source> streams, const std::string& state, bool failed = false) {
					archive->SetReceiverStreams(receiver.token, receiver.revision, std::move(streams), state, failed);
				};
				const bool enabled = !config.uri.empty() && (config.mode == "AlwaysConnect" ||
					(config.mode == "AutoConnect" && receiver.demanded));
				if (!enabled)
				{
					if (receiver.state != "NotConnected")
						publish({}, "NotConnected");
					connections.erase(receiver.token);
					continue;
				}
				auto& item = connections[receiver.token];
				if (!item)
					item = std::make_unique<Connection>(receiver);
				auto& connection = *item;
				const auto now = Clock::now();
				if (!connection.pipeline && now < connection.retry)
					continue;
				bool failed = false;
				if (!connection.pipeline)
				{
					publish({}, "Connecting");
					failed = !connection.Start();
				}
				else
				{
					auto* message = gst_bus_pop_filtered(connection.bus,
						static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
					if (message)
					{
						gst_message_unref(message);
						failed = true;
					}
					auto streams = connection.ActiveStreams(now);
					if (!failed && !streams.empty())
					{
						publish(std::move(streams), "Connected");
						connection.backoff = 1s;
					}
					else
						failed = failed || receiver.state == "Connected" || now - connection.started >= ConnectTimeout;
				}
				if (failed)
				{
					publish({}, "NotConnected", receiver.state != "Connected");
					connection.Reset();
					connection.retry = now + connection.backoff;
					connection.backoff = std::min(connection.backoff * 2, 8s);
				}
			}
		}
		catch (const std::exception&)
		{
			logger.Error("Cannot update Receiver connection state");
		}
		std::unique_lock lock(mutex);
		wake.wait_for(lock, stop, PollInterval, [] { return false; });
	}
}
} // namespace

ReceiverConnections::ReceiverConnections(std::shared_ptr<RecordingArchive> archive, const ILogger& logger)
	: worker_([archive = std::move(archive), &logger](std::stop_token stop) {
		Run(stop, archive, logger);
	})
{
}
} // namespace osrv::rtsp
