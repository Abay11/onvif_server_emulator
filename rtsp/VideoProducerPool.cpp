#include "VideoProducerPool.h"
#include "../Logger.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>

#include <map>
#include <mutex>
#include <stdexcept>

namespace osrv::rtsp
{
namespace
{
struct ProducerKey
{
	std::string launch;
	OsdPlan plan;
	auto operator<=>(const ProducerKey&) const = default;
};

class Producer
{
public:
	Producer(const ProducerKey& key, const std::shared_ptr<const osd::Catalog>& catalog,
					 const std::shared_ptr<ptz::Controller>& ptz)
	{
		GError* error = nullptr;
		pipeline_ =
				gst_parse_launch((key.launch + " ! appsink name=encoded sync=false max-buffers=4 drop=true").c_str(), &error);
		if (error || !pipeline_)
		{
			std::string message = error ? error->message : "Could not create video producer";
			g_clear_error(&error);
			if (pipeline_)
				gst_object_unref(pipeline_);
			throw std::runtime_error(message);
		}
		AttachOsd(pipeline_, key.plan, catalog, ptz);
		auto* sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline_), "encoded"));
		GstAppSinkCallbacks callbacks{};
		callbacks.new_sample = +[](GstAppSink* sink, gpointer data) {
			auto* sample = gst_app_sink_pull_sample(sink);
			if (!sample)
				return GST_FLOW_FLUSHING;
			static_cast<Producer*>(data)->Publish(sample);
			gst_sample_unref(sample);
			return GST_FLOW_OK;
		};
		gst_app_sink_set_callbacks(sink, &callbacks, this, nullptr);
		gst_object_unref(sink);
	}

	~Producer()
	{
		gst_element_set_state(pipeline_, GST_STATE_NULL);
		gst_object_unref(pipeline_);
	}

	void Prepare()
	{
		if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
			throw std::runtime_error("Unable to start video producer");
	}

	void Subscribe(GstAppSrc* source, GstClockTime offset)
	{
		std::lock_guard lock(mutex_);
		consumers_.try_emplace(source, Cursor{.offset = offset, .next = offset});
	}

	GstClockTime Remove(GstAppSrc* source)
	{
		std::lock_guard lock(mutex_);
		const auto entry = consumers_.extract(source);
		return entry.empty() ? 0 : entry.mapped().next;
	}

private:
	struct Cursor
	{
		GstClockTime start = GST_CLOCK_TIME_NONE;
		GstClockTime offset = 0, next = 0;
		bool discontinuity = true;
	};

	void Publish(GstSample* sample)
	{
		auto* input = gst_sample_get_buffer(sample);
		const auto time = GST_BUFFER_PTS(input);
		if (!GST_CLOCK_TIME_IS_VALID(time))
			return;
		std::lock_guard lock(mutex_);
		for (auto& [source, cursor] : consumers_)
		{
			if (gst_app_src_get_current_level_buffers(source) >= 8)
			{
				cursor.discontinuity = true;
				continue;
			}
			if (!GST_CLOCK_TIME_IS_VALID(cursor.start))
				cursor.start = time;
			if (time < cursor.start)
				continue;

			auto* output = gst_buffer_copy(input);
			GST_BUFFER_PTS(output) = cursor.offset + time - cursor.start;
			GST_BUFFER_DTS(output) = GST_BUFFER_DTS_IS_VALID(input) && GST_BUFFER_DTS(input) >= cursor.start
																	 ? cursor.offset + GST_BUFFER_DTS(input) - cursor.start
																	 : GST_CLOCK_TIME_NONE;
			if (cursor.discontinuity)
			{
				gst_app_src_set_caps(source, gst_sample_get_caps(sample));
				GST_BUFFER_FLAG_SET(output, GST_BUFFER_FLAG_DISCONT);
			}
			const auto duration = GST_BUFFER_DURATION(output);
			const auto next = GST_BUFFER_PTS(output) + (GST_CLOCK_TIME_IS_VALID(duration) && duration > 0 ? duration : 1);
			cursor.discontinuity = gst_app_src_push_buffer(source, output) != GST_FLOW_OK;
			if (!cursor.discontinuity)
				cursor.next = next;
		}
	}

	GstElement* pipeline_ = nullptr;
	std::mutex mutex_;
	std::map<GstAppSrc*, Cursor> consumers_;
};

struct Subscription
{
	Subscription(GstAppSrc* source, std::string launch, std::shared_ptr<LiveOsdContext> context)
			: source(source), launch(std::move(launch)), context(std::move(context))
	{
	}

	~Subscription()
	{
		if (producer)
			producer->Remove(source);
		gst_object_unref(source);
	}

	GstAppSrc* source;
	const std::string launch;
	const std::shared_ptr<LiveOsdContext> context;
	OsdPlan plan;
	std::shared_ptr<const osd::Catalog::List> previous;
	std::shared_ptr<const OsdContext> profile;
	std::shared_ptr<Producer> producer;
};
} // namespace

struct VideoProducerPool::State
{
	State(ILogger& logger, std::shared_ptr<const osd::Catalog> catalog, std::shared_ptr<ptz::Controller> ptz)
			: logger(logger), catalog(std::move(catalog)), ptz(std::move(ptz))
	{
	}

	void Update(Subscription& subscription, const std::shared_ptr<const osd::Catalog::List>& overlays)
	{
		const auto context = subscription.context ? subscription.context->load() : nullptr;
		if (subscription.producer && subscription.previous == overlays && subscription.profile == context)
			return;
		auto plan = context && overlays ? PrepareOsd(*overlays, *context) : OsdPlan{};
		if (subscription.producer && subscription.plan == plan)
		{
			subscription.previous = overlays;
			subscription.profile = context;
			return;
		}
		std::erase_if(producers, [](const auto& entry) { return entry.second.expired(); });
		const ProducerKey key{subscription.launch, plan};
		auto& entry = producers[key];
		auto replacement = entry.lock();
		if (!replacement)
		{
			replacement = std::make_shared<Producer>(key, catalog, ptz);
			replacement->Prepare();
			entry = replacement;
			logger.Debug("Created live video producer (" + std::to_string(producers.size()) + " active)");
		}
		auto offset = subscription.producer ? subscription.producer->Remove(subscription.source) : 0;
		replacement->Subscribe(subscription.source, offset);
		subscription.plan = std::move(plan);
		subscription.previous = overlays;
		subscription.profile = context;
		subscription.producer = std::move(replacement);
	}

	void Refresh()
	{
		const auto overlays = catalog->Snapshot();
		std::lock_guard lock(mutex);
		std::erase_if(subscriptions, [&](const auto& weak) {
			if (auto subscription = weak.lock())
			{
				try
				{
					Update(*subscription, overlays);
				}
				catch (const std::exception& error)
				{
					logger.Error(error.what());
				}
				return false;
			}
			return true;
		});
	}

	ILogger& logger;
	const std::shared_ptr<const osd::Catalog> catalog;
	const std::shared_ptr<ptz::Controller> ptz;
	std::mutex mutex;
	std::map<ProducerKey, std::weak_ptr<Producer>> producers;
	std::vector<std::weak_ptr<Subscription>> subscriptions;
};

VideoProducerPool::VideoProducerPool(ILogger& logger, GMainContext* context,
																		 std::shared_ptr<const osd::Catalog> catalog, std::shared_ptr<ptz::Controller> ptz)
		: state_(std::make_shared<State>(logger, std::move(catalog), std::move(ptz))), refresh_(nullptr)
{
	if (!state_->catalog)
		return;
	refresh_ = g_timeout_source_new(100);
	g_source_set_callback(
			refresh_,
			+[](gpointer data) -> gboolean {
				(*static_cast<std::shared_ptr<State>*>(data))->Refresh();
				return G_SOURCE_CONTINUE;
			},
			new std::shared_ptr<State>(state_), +[](gpointer data) { delete static_cast<std::shared_ptr<State>*>(data); });
	g_source_attach(refresh_, context);
}

VideoProducerPool::~VideoProducerPool()
{
	Stop();
}

void VideoProducerPool::Stop()
{
	if (refresh_)
	{
		g_source_destroy(refresh_);
		g_source_unref(refresh_);
		refresh_ = nullptr;
	}
}

void VideoProducerPool::Attach(GstRTSPMediaFactory* factory, std::string launch,
															 std::shared_ptr<LiveOsdContext> context)
{
	struct Binding
	{
		std::shared_ptr<State> state;
		std::string launch;
		std::shared_ptr<LiveOsdContext> context;
	};
	g_signal_connect_data(
			factory, "media-configure", G_CALLBACK((+[](GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer data) {
				const auto& [state, launch, context] = *static_cast<Binding*>(data);
				auto* pipeline = gst_rtsp_media_get_element(media);
				auto* source = GST_APP_SRC(gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "shared_video"));
				gst_object_unref(pipeline);
				if (!source)
					return;
				auto subscription = std::make_shared<Subscription>(source, launch, context);
				try
				{
					{
						std::lock_guard lock(state->mutex);
						const auto overlays = state->catalog ? state->catalog->Snapshot() : nullptr;
						state->Update(*subscription, overlays);
						state->subscriptions.emplace_back(subscription);
					}
					using Handle = std::shared_ptr<Subscription>;
					g_object_set_data_full(
							G_OBJECT(media), "encoded-video-subscription", new Handle(subscription),
							+[](gpointer data) { delete static_cast<Handle*>(data); });
					g_signal_connect(media, "unprepared", G_CALLBACK((+[](GstRTSPMedia* media, gpointer) {
														 g_object_set_data(G_OBJECT(media), "encoded-video-subscription", nullptr);
													 })),
													 nullptr);
				}
				catch (const std::exception& error)
				{
					state->logger.Error(error.what());
				}
			})),
			new Binding{state_, std::move(launch), std::move(context)},
			+[](gpointer data, GClosure*) { delete static_cast<Binding*>(data); }, G_CONNECT_DEFAULT);
}
} // namespace osrv::rtsp
