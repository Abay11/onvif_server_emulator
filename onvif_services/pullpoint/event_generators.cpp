#include "event_generators.h"
#include "../../utility/AnalyticsRules.h"
#include "../../utility/FieldDetector.h"
#include "../../utility/LineDetector.h"

#include "../utility/DateTime.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace osrv
{
	namespace event
	{
	namespace
	{
	constexpr std::array LineWaypoints{-0.75, -0.25, 0.25, 0.75, 0.75, 0.25, -0.25, -0.75};
	constexpr auto SceneInterval = std::chrono::milliseconds(200);
	constexpr const char* TrackedObject = "1";
	}

	FaceRecognitionEventGenerator::FaceRecognitionEventGenerator(std::shared_ptr<utility::AnalyticsRules> detector,
			boost::asio::io_context& io, const ILogger& logger)
			: IEventGenerator(30, utility::face::Topic, io, logger), detector_(std::move(detector))
	{
	}

	std::deque<NotificationMessage> FaceRecognitionEventGenerator::GenerateSynchronizationEvent() const
	{
		return {};
	}

	void FaceRecognitionEventGenerator::generate_event()
	{
		utility::face::Sample sample{step_++ % 3};
		const auto sources = VideoSource().empty() ? detector_->VideoSources() : std::vector<std::string>{VideoSource()};
		for (const auto& source : sources)
			for (const auto& event : detector_->SampleFace(source, sample))
				event_signal_(event);
	}

	LicensePlateEventGenerator::LicensePlateEventGenerator(std::shared_ptr<utility::AnalyticsRules> detector,
			boost::asio::io_context& io, const ILogger& logger)
			: IEventGenerator(30, utility::lpr::Topic, io, logger), detector_(std::move(detector))
	{
	}

	std::deque<NotificationMessage> LicensePlateEventGenerator::GenerateSynchronizationEvent() const
	{
		return {};
	}

	void LicensePlateEventGenerator::generate_event()
	{
		auto sample = utility::lpr::SyntheticSample(step_++);
		const auto sources = VideoSource().empty() ? detector_->VideoSources() : std::vector<std::string>{VideoSource()};
		for (const auto& source : sources)
			for (const auto& event : detector_->SamplePlate(source, sample))
				event_signal_(event);
	}

	MotionRegionEventGenerator::MotionRegionEventGenerator(std::shared_ptr<utility::AnalyticsRules> detector,
																												 int interval, boost::asio::io_context& io,
																												 const ILogger& logger)
			: IEventGenerator(interval, utility::AnalyticsRules::Topic, io, logger), detector_(std::move(detector))
	{
	}

	std::deque<NotificationMessage> MotionRegionEventGenerator::GenerateSynchronizationEvent() const
	{
		return detector_->Synchronize();
	}

	void MotionRegionEventGenerator::generate_event()
	{
		// A reproducible synthetic point traverses the default source in pixel coordinates.
		++step_;
		const auto x = ((step_ % 8) + 0.5) / 8.0;
		const auto strength = step_ % 2 ? 0.75 : 0.0;
		auto events = VideoSource().empty() ? detector_->Sample(x * 1280.0, 360.0, strength) :
				detector_->Sample(x, 0.5, strength, VideoSource());
		for (auto& event : events)
			event_signal_(event);
	}

	LineDetectorEventGenerator::LineDetectorEventGenerator(std::shared_ptr<utility::AnalyticsRules> detector,
			int interval, boost::asio::io_context& io, const ILogger& logger)
			: IEventGenerator(interval, utility::line::Topic, io, logger), detector_(std::move(detector)), scene_timer_(io)
	{
		if (interval <= 0)
			throw std::invalid_argument("LineDetector.EventGenerationTimeout must be positive");
	}

	void LineDetectorEventGenerator::Run()
	{
		if (running_)
			return;
		segment_start_ = SceneClock::now();
		IEventGenerator::Run();
		ScheduleScene();
	}

	void LineDetectorEventGenerator::Stop()
	{
		IEventGenerator::Stop();
		scene_timer_.cancel();
	}

	void LineDetectorEventGenerator::Configure(int interval, bool automatic)
	{
		const auto now = SceneClock::now();
		const auto origin = running_ ? ScenePosition(now) : segment_origin_;
		IEventGenerator::Configure(interval, automatic);
		segment_origin_ = origin;
		segment_start_ = now;
	}

	double LineDetectorEventGenerator::ScenePosition(SceneClock::time_point now) const
	{
		const auto end = automatic_ ? alarm_timer_.expiry() : segment_start_ + std::chrono::seconds(event_interval_);
		if (end <= segment_start_)
			return segment_origin_;
		const auto progress = std::chrono::duration<double>(now - segment_start_) / (end - segment_start_);
		return std::lerp(segment_origin_, LineWaypoints[step_], std::clamp(progress, 0.0, 1.0));
	}

	void LineDetectorEventGenerator::ScheduleScene()
	{
		scene_timer_.expires_after(SceneInterval);
		const auto deadline = scene_timer_.expiry();
		scene_timer_.async_wait([this, deadline](const boost::system::error_code& error) {
			if (error || !running_ || deadline != scene_timer_.expiry())
				return;
			const auto x = ScenePosition(SceneClock::now());
			const auto sources = VideoSource().empty() ? detector_->VideoSources() : std::vector<std::string>{VideoSource()};
			for (const auto& source : sources)
				detector_->ObserveTrackedObject(source, TrackedObject, x, 0.0, "Human");
			ScheduleScene();
		});
	}

	std::deque<NotificationMessage> LineDetectorEventGenerator::GenerateSynchronizationEvent() const
	{
		return {};
	}

	void LineDetectorEventGenerator::generate_event()
	{
		const auto x = LineWaypoints[step_];
		step_ = (step_ + 1) % LineWaypoints.size();
		segment_origin_ = x;
		segment_start_ = SceneClock::now();
		const auto sources = VideoSource().empty() ? detector_->VideoSources() : std::vector<std::string>{VideoSource()};
		for (const auto& source : sources)
			for (const auto& event : detector_->SampleObject(source, TrackedObject, x, 0.0, "Human"))
				event_signal_(event);
	}

	LineCountingEventGenerator::LineCountingEventGenerator(std::shared_ptr<utility::AnalyticsRules> detector,
			boost::asio::io_context& io, const ILogger& logger)
			: IEventGenerator(30, utility::counting::Topic, io, logger), detector_(std::move(detector))
	{
	}

	std::deque<NotificationMessage> LineCountingEventGenerator::GenerateSynchronizationEvent() const
	{
		return detector_->SynchronizeCounts();
	}

	void LineCountingEventGenerator::generate_event()
	{
		for (const auto& event : detector_->TickCounting(VideoSource()))
			event_signal_(event);
	}
	FieldDetectorEventGenerator::FieldDetectorEventGenerator(std::shared_ptr<utility::AnalyticsRules> detector,
																													 boost::asio::io_context& io, const ILogger& logger)
			: IEventGenerator(30, utility::field::Topic, io, logger), detector_(std::move(detector))
	{
	}

	std::deque<NotificationMessage> FieldDetectorEventGenerator::GenerateSynchronizationEvent() const
	{
		return detector_->SynchronizeFields();
	}

	void FieldDetectorEventGenerator::generate_event()
	{
		for (const auto& event : detector_->TickFields(VideoSource()))
			event_signal_(event);
	}

		MotionAlarmEventGenerator::MotionAlarmEventGenerator(const std::string& source_token,
			int interval, const std::string& topic,
			boost::asio::io_context& io_context, const ILogger& logger_)
			: IEventGenerator(interval, topic, io_context, logger_),
			source_token_(source_token)
		{
		}

		std::deque<NotificationMessage> MotionAlarmEventGenerator::GenerateSynchronizationEvent() const
		{
			TRACE_LOG(logger_);

			NotificationMessage nm;
			nm.topic = notifications_topic_;
			nm.utc_time = utility::datetime::system_utc_datetime();
			nm.property_operation = "Initialized";
			nm.source_item_descriptions.push_back({"Source", source_token_});
			nm.data_name = "State";
			nm.data_value = state_ ? "true" : "false";

			return { nm };
		}

		void MotionAlarmEventGenerator::generate_event()
		{
			TRACE_LOG(logger_);

			NotificationMessage nm;
			nm.topic = notifications_topic_;
			nm.utc_time = utility::datetime::system_utc_datetime();
			nm.property_operation = "Changed";
			nm.source_item_descriptions.push_back({"Source", source_token_});
			nm.data_name = "State";
			// each time invert state
			nm.data_value = InvertState() ? "true" : "false";

			event_signal_(nm);
		}

		CellMotionEventGenerator::CellMotionEventGenerator(const std::string& vsc_token, const std::string& vac_token,
			const std::string& rule,
			const std::string& din,
			int interval, const std::string& topic, boost::asio::io_context& io_context, const ILogger& logger_)
			: IEventGenerator(interval, topic, io_context, logger_)
			,video_source_configuration_token_(vsc_token)
			,video_analytics_configuration_token_(vac_token)
			,rule_(rule)
			,data_item_name_(din)
		{
		}

		std::deque<NotificationMessage> CellMotionEventGenerator::GenerateSynchronizationEvent() const
		{
			TRACE_LOG(logger_);

			NotificationMessage nm;
			nm.topic = notifications_topic_;
			nm.utc_time = utility::datetime::system_utc_datetime();
			nm.property_operation = "Initialized";
			nm.source_item_descriptions.push_back({"VideoSourceConfigurationToken", video_source_configuration_token_});
			nm.source_item_descriptions.push_back({"VideoAnalyticsConfigurationToken", video_analytics_configuration_token_});
			nm.source_item_descriptions.push_back({"Rule", rule_});
			nm.data_name = data_item_name_;
			nm.data_value = state_ ? "true" : "false";

			return { nm };
		}

		void CellMotionEventGenerator::generate_event()
		{
			TRACE_LOG(logger_);

			NotificationMessage nm;
			nm.topic = notifications_topic_;
			nm.utc_time = utility::datetime::system_utc_datetime();
			nm.property_operation = "Changed";
			nm.source_item_descriptions.push_back({"VideoSourceConfigurationToken", video_source_configuration_token_});
			nm.source_item_descriptions.push_back({"VideoAnalyticsConfigurationToken", video_analytics_configuration_token_});
			nm.source_item_descriptions.push_back({"Rule", rule_});
			nm.data_name = data_item_name_;
			nm.data_value = "false";
			// each time invert state
			nm.data_value = InvertState() ? "true" : "false";

			event_signal_(nm);
		}

		AudioDetectectionEventGenerator::AudioDetectectionEventGenerator(const std::string& sct,
			const std::string& acf, const std::string& r, const std::string& din,
			int timeout, const std::string& topic, boost::asio::io_context& ioc, const ILogger& logger)
			: IEventGenerator(timeout, topic, ioc, logger)
			, source_configuration_token_(sct)
			, analytics_configuration_token_(acf)
			, rule_(r)
			, data_item_name_(din)
		{
		}

		std::deque<NotificationMessage> AudioDetectectionEventGenerator::GenerateSynchronizationEvent() const
		{
			TRACE_LOG(logger_);

			NotificationMessage nm;
			nm.topic = notifications_topic_;
			nm.utc_time = utility::datetime::system_utc_datetime();
			nm.property_operation = "Initialized";
			nm.source_item_descriptions.push_back({"AudioSourceConfigurationToken", source_configuration_token_});
			nm.source_item_descriptions.push_back({"AudioAnalyticsConfigurationToken", 
				analytics_configuration_token_});
			nm.source_item_descriptions.push_back({"Rule", rule_});
			nm.data_name = data_item_name_;
			nm.data_value = state_ ? "true" : "false";

			return { nm };
		}

		void AudioDetectectionEventGenerator::generate_event()
		{
			TRACE_LOG(logger_);

			NotificationMessage nm;
			nm.topic = notifications_topic_;
			nm.utc_time = utility::datetime::system_utc_datetime();
			nm.property_operation = "Changed";
			nm.source_item_descriptions.push_back({"AudioSourceConfigurationToken",
				source_configuration_token_});
			nm.source_item_descriptions.push_back({"AudioAnalyticsConfigurationToken",
				analytics_configuration_token_});
			nm.source_item_descriptions.push_back({"Rule", rule_});
			nm.data_name = data_item_name_;
			// each time invert state
			nm.data_value = InvertState() ? "true" : "false";

			event_signal_(nm);
		}
}
}
