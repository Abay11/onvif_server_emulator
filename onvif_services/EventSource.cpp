#include "EventSource.h"

#include "../Logger.h"
#include "../utility/DetectorControls.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/ConfigValidation.h"
#include "../utility/DateTime.hpp"
#include "../utility/SystemJournal.h"
#include "pullpoint/event_generators.h"

#include <algorithm>
#include <stdexcept>

namespace osrv::event
{
EventSubscription::EventSubscription(EventQueueLimits limits, TopicPredicate predicate, ContentPredicate content)
		: limits_(limits), predicate_(std::move(predicate)), content_(std::move(content))
{
	if (!limits.messages || !limits.bytes)
		throw std::invalid_argument("Event queue limits must be positive");
}

EventSubscription::~EventSubscription()
{
	Close();
}

EventSubscription::Batch EventSubscription::Take(std::size_t limit)
{
	std::lock_guard lock(mutex_);
	Batch batch;
	batch.dropped = std::exchange(dropped_, 0);
	batch.needs_synchronization = needs_synchronization_;
	while (limit-- && !messages_.empty())
	{
		bytes_ -= messages_.front().bytes;
		batch.messages.push_back(std::move(messages_.front().message));
		messages_.pop_front();
	}
	return batch;
}

void EventSubscription::AsyncWait(boost::asio::io_context& context, std::function<void()> ready)
{
	std::lock_guard lock(mutex_);
	++wait_generation_;
	if (closed_)
		return;
	wait_context_ = &context;
	ready_ = std::move(ready);
	if (!messages_.empty() || dropped_)
		Wake();
}

void EventSubscription::CancelWait()
{
	std::lock_guard lock(mutex_);
	++wait_generation_;
	ready_ = {};
}

void EventSubscription::Close()
{
	std::lock_guard lock(mutex_);
	closed_ = true;
	++wait_generation_;
	ready_ = {};
	messages_.clear();
	bytes_ = 0;
}

bool EventSubscription::NeedsSynchronization() const
{
	std::lock_guard lock(mutex_);
	return needs_synchronization_;
}

void EventSubscription::MarkSynchronized()
{
	std::lock_guard lock(mutex_);
	needs_synchronization_ = false;
}

void EventSubscription::Wake()
{
	// Called with mutex_ held. A wait posts at most one completion; slow readers
	// cannot accumulate an unbounded queue of notification callbacks.
	if (!ready_)
		return;
	auto callback = std::move(ready_);
	ready_ = {};
	auto generation = wait_generation_;
	boost::asio::post(*wait_context_, [weak = weak_from_this(), generation, callback = std::move(callback)]() {
		if (auto self = weak.lock())
		{
			{
				std::lock_guard lock(self->mutex_);
				if (self->closed_ || self->wait_generation_ != generation)
					return;
			}
			callback();
		}
	});
}

bool EventSubscription::Enqueue(NotificationPtr message, std::size_t bytes, bool snapshot)
{
	// A skipped event is not a loss, and does not change the queue or its wait.
	if ((predicate_ && !predicate_(message->topic)) || (content_ && !content_(*message)))
		return true;
	std::lock_guard lock(mutex_);
	if (closed_)
		return true;
	bool retained_all = true;
	if (bytes > limits_.bytes)
	{
		++dropped_;
		retained_all = false;
	}
	else
	{
		auto available = limits_.bytes - bytes_;
		auto remaining = messages_.size();
		auto first_retained = messages_.begin();
		while (remaining >= limits_.messages || available < bytes)
		{
			if (snapshot && first_retained->message->property_operation.empty())
			{
				// Retry after the consumer drains the transient backlog.
				needs_synchronization_ = true;
				return false;
			}
			available += first_retained->bytes;
			--remaining;
			++first_retained;
		}
		auto evicted = messages_.size() - remaining;
		messages_.erase(messages_.begin(), first_retained);
		dropped_ += evicted;
		retained_all = evicted == 0;
		bytes_ = limits_.bytes - available;
		messages_.push_back({std::move(message), bytes});
		bytes_ += bytes;
	}
	if (!retained_all)
		needs_synchronization_ = true;
	Wake();
	return retained_all;
}

EventSource::EventSource(const ILogger& logger, std::shared_ptr<SystemJournal> journal,
												 std::shared_ptr<DetectorControls> controls)
		: logger_(logger), journal_(std::move(journal)), controls_(std::move(controls)),
			work_(boost::asio::make_work_guard(io_context_)), worker_([this]() { io_context_.run(); })
{
}

EventSource::~EventSource()
{
	Invoke([this]() {
		custom_timers_.clear();
		connections_.clear();
		for (const auto& generator : generators_)
			generator->Stop();
		for (const auto& weak : subscriptions_)
			if (auto subscription = weak.lock())
				subscription->Close();
	});
	work_.reset();
	io_context_.stop();
	worker_.join();
}

void EventSource::AddGenerator(std::shared_ptr<IEventGenerator> generator)
{
	Invoke([this, generator = std::move(generator)]() {
		if (!generator || running_)
			throw std::logic_error("Register non-null generators before EventSource::Run");
		connections_.emplace_back(generator->Connect([this, videoSource = generator->VideoSource()](NotificationMessage message) {
			if (message.VideoSource().empty())
				message.video_source = videoSource;
			boost::asio::dispatch(io_context_,
														[this, message = std::move(message)]() mutable { Publish(std::move(message)); });
		}));
		generators_.push_back(generator);
	});
}

void EventSource::AddPropertySnapshot(PropertySnapshot snapshot, EventQueueLimits reserve)
{
	Invoke([this, snapshot = std::move(snapshot), reserve] {
		if (!snapshot || running_)
			throw std::logic_error("Register non-null property snapshots before EventSource::Run");
		property_snapshots_.push_back(snapshot);
		property_reserve_.messages += reserve.messages;
		property_reserve_.bytes += reserve.bytes;
	});
}

void EventSource::Post(NotificationMessage message)
{
	boost::asio::dispatch(io_context_, [this, message = std::move(message)]() mutable { Publish(std::move(message)); });
}

bool EventSource::HasDetector(const std::string& id, const std::string& videoSource)
{
	return Invoke([&]() {
		return controls_ && std::any_of(generators_.begin(), generators_.end(), [&](const auto& generator) {
						 return controls_->IdForTopic(generator->Topic()) == id &&
								(videoSource.empty() || generator->VideoSource() == videoSource);
					 });
	});
}
void EventSource::ConfigureDetector(const std::string& id, int interval, bool automatic, bool enabled,
															 const std::string& videoSource)
{
	Invoke([&]() {
		if (!HasDetector(id, videoSource))
			throw std::invalid_argument("Detector unavailable");
		if (interval < 1)
			throw std::invalid_argument("Invalid event interval");
		if (videoSource.empty())
		{
			controls_->Set(id, enabled);
			controls_->SetAutomatic(id, automatic);
		}
		else
			controls_->ConfigureSource(id, videoSource, enabled, automatic);
		for (const auto& generator : generators_)
			if (controls_->IdForTopic(generator->Topic()) == id &&
					(videoSource.empty() || generator->VideoSource() == videoSource))
				// Line sampling still drives counting and field rules when line notifications are disabled.
				generator->Configure(interval, (enabled && automatic) || id == "tt:LineDetector");
	});
}
void EventSource::GenerateOnce(const std::string& id, const std::string& configuration, const std::string& rule,
														 const std::string& videoSource)
{
	Invoke([&]() {
		if (!running_ || !HasDetector(id, videoSource))
			throw std::runtime_error("Detector unavailable");
		if (!controls_->Enabled(id, videoSource) || (id.starts_with("tt:") && !controls_->Enabled("rules")) ||
				(!configuration.empty() && !controls_->RuleEnabled(configuration, rule)))
			throw std::runtime_error("Detector disabled");
		manual_ = true;
		manual_id_ = id;
		manual_configuration_ = configuration;
		manual_rule_ = rule;
		try
		{
			for (const auto& generator : generators_)
				if (controls_->IdForTopic(generator->Topic()) == id &&
						(videoSource.empty() || generator->VideoSource() == videoSource))
					generator->GenerateOnce();
		}
		catch (...)
		{
			manual_ = false;
			throw;
		}
		manual_ = false;
	});
}

void EventSource::BindCustomSources(ChannelSources channels, std::shared_ptr<utility::AnalyticsRules> rules)
{
	custom_channels_ = std::move(channels);
	custom_rules_ = std::move(rules);
}

std::vector<CustomSourceChoice> EventSource::CustomSources() const
{
	return CustomSourceChoices(custom_channels_, custom_rules_ ? custom_rules_->Snapshot() : boost::property_tree::ptree{});
}

std::shared_ptr<const CustomDetectorCatalog> EventSource::CustomDetectors() const
{
	return custom_catalog_.load();
}

void EventSource::CommitCustomDetectors(CustomDetectorCatalog catalog, const std::string& changedId,
		const std::function<void()>& persist)
{
	auto prepared = std::make_shared<const CustomDetectorCatalog>(std::move(catalog));
	Invoke([&, prepared] {
		std::map<std::string, std::shared_ptr<CustomTimer>> timers;
		for (std::size_t index = 0; index < prepared->size(); ++index)
		{
			const auto& detector = (*prepared)[index];
			if (changedId.empty() || detector.id == changedId)
				ResolveCustomSources(detector, CustomSources(), "/CustomDetectors/" + std::to_string(index),
						changedId.empty());
			if (!detector.enabled || !detector.automatic)
				continue;
			const auto current = custom_timers_.find(detector.id);
			if (current != custom_timers_.end() && current->second->interval == detector.interval)
				timers.emplace(detector.id, current->second);
			else
			{
				auto timer = std::make_shared<CustomTimer>(CustomTimer{
						boost::asio::steady_timer(io_context_), detector.id, detector.interval});
				ScheduleCustomTimer(timer);
				timers.emplace(detector.id, std::move(timer));
			}
		}
		if (persist)
			persist();
		custom_timers_.swap(timers);
		custom_catalog_.store(prepared);
	});
}

void EventSource::ScheduleCustomTimer(const std::shared_ptr<CustomTimer>& timer)
{
	timer->timer.expires_after(std::chrono::seconds(timer->interval));
	timer->timer.async_wait([this, weak = std::weak_ptr(timer)](const boost::system::error_code& error) {
		const auto current = weak.lock();
		if (error || !current)
			return;
		const auto catalog = CustomDetectors();
		const auto detector = std::ranges::find(*catalog, current->id, &CustomDetector::id);
		if (detector == catalog->end())
			return;
		try
		{
			if (running_)
				GenerateCustom(*detector);
		}
		catch (const utility::ConfigValidationError&)
		{
			// A referenced source may be deleted through Analytics SOAP.
		}
		ScheduleCustomTimer(current);
	});
}

void EventSource::GenerateCustom(const CustomDetector& detector)
{
	auto message = ResolveCustomSources(detector, CustomSources(), "/SourceBinding");
	message.utc_time = utility::datetime::system_utc_datetime();
	for (const auto& field : detector.data)
		message.data_simple_items.emplace_back(field.name, field.Sample(custom_random_));
	Publish(std::move(message), true);
}

void EventSource::RunCustomDetector(const std::string& id)
{
	Invoke([&] {
		const auto catalog = CustomDetectors();
		const auto detector = std::ranges::find(*catalog, id, &CustomDetector::id);
		if (!running_ || detector == catalog->end())
			throw utility::RuleFault("DetectorUnavailable", true);
		if (!detector->enabled)
			throw utility::RuleFault("DetectorDisabled", true);
		GenerateCustom(*detector);
	});
}

void EventSource::Run()
{
	Invoke([this]() {
		if (running_)
			return;
		running_ = true;
		for (const auto& generator : generators_)
			generator->Run();
	});
}

boost::asio::io_context& EventSource::GetIoContext()
{
	return io_context_;
}

void EventSource::SetNamespaces(std::map<std::string, std::string> namespaces)
{
	Invoke([this, namespaces = std::move(namespaces)]() {
		if (running_)
			throw std::logic_error("Configure event namespaces before EventSource::Run");
		namespaces_ = namespaces;
	});
}

std::map<std::string, std::string> EventSource::Namespaces()
{
	return Invoke([this]() { return namespaces_; });
}

std::shared_ptr<EventSubscription> EventSource::Subscribe(EventQueueLimits limits, bool initial_state,
		TopicPredicate predicate)
{
	return Subscribe(limits, initial_state, std::move(predicate), {});
}

std::shared_ptr<EventSubscription> EventSource::Subscribe(EventQueueLimits limits, bool initial_state,
		TopicPredicate predicate, ContentPredicate content)
{
	return Invoke([this, limits, initial_state, predicate = std::move(predicate), content = std::move(content)]() mutable {
		std::erase_if(subscriptions_, [](const auto& weak) { return weak.expired(); });
		limits.messages += property_reserve_.messages;
		limits.bytes += property_reserve_.bytes;
		auto subscription = std::shared_ptr<EventSubscription>(new EventSubscription(limits, std::move(predicate), std::move(content)));
		subscriptions_.push_back(subscription);
		if (initial_state)
			Synchronize(subscription);
		return subscription;
	});
}

void EventSource::Synchronize(const std::shared_ptr<EventSubscription>& subscription)
{
	if (!subscription)
		throw std::invalid_argument("Cannot synchronize a null event subscription");
	Invoke([this, subscription]() {
		bool complete = true;
		const auto enqueue = [&](NotificationMessage message) {
			auto bytes = notification_size(message);
			complete = subscription->Enqueue(
				std::make_shared<const NotificationMessage>(std::move(message)), bytes, true) && complete;
		};
		for (const auto& generator : generators_)
			for (auto& message : generator->GenerateSynchronizationEvent())
			{
				if (message.VideoSource().empty())
					message.video_source = generator->VideoSource();
				// Transient notifications do not have an initialization state.
				if (message.property_operation != "Initialized" ||
						(!generator->VideoSource().empty() && message.VideoSource() != generator->VideoSource()) ||
						(controls_ && !controls_->Allows(message)))
					continue;
				enqueue(std::move(message));
			}
		for (const auto& snapshot : property_snapshots_)
			for (auto& message : snapshot())
				enqueue(std::move(message));
		if (complete)
			subscription->MarkSynchronized();
		else
			logger_.Warn("Event property snapshot exceeds consumer queue limits; resynchronization still required");
	});
}

void EventSource::Publish(NotificationMessage message, bool custom)
{
	if (controls_ && !custom)
	{
		if (!controls_->Allows(message))
			return;
		const auto id = controls_->IdForTopic(message.topic);
		if (!manual_ && !controls_->Automatic(id, message.VideoSource()))
			return;
		if (manual_)
		{
			if (id != manual_id_)
				return;
			if (!manual_configuration_.empty())
			{
				if (message.analytics_configuration != manual_configuration_)
					return;
				const auto matches = std::any_of(
						message.source_item_descriptions.begin(), message.source_item_descriptions.end(), [&](const auto& item) {
							return (item.first == "Rule" || item.first == "RuleName") && item.second == manual_rule_;
						});
				if (!matches)
					return;
			}
		}
	}
	if (journal_)
		journal_->Detector(message);
	auto bytes = notification_size(message);
	auto immutable = std::make_shared<const NotificationMessage>(std::move(message));
	std::erase_if(subscriptions_, [](const auto& weak) { return weak.expired(); });
	for (const auto& weak : subscriptions_)
		if (auto subscription = weak.lock())
		{
			auto already_lost = subscription->NeedsSynchronization();
			if (!subscription->Enqueue(immutable, bytes) && !already_lost)
				logger_.Warn("Event consumer queue overflow; notifications dropped and property resynchronization required");
		}
}
} // namespace osrv::event
