#include "../onvif_services/EventSource.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/SystemJournal.h"
#include "../utility/DetectorControls.h"
#include "../onvif_services/pullpoint/event_generators.h"
#include "../onvif_services/pullpoint/pull_point.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/test/unit_test.hpp>

#include <fstream>
#include <sstream>

namespace
{
using namespace osrv::event;
namespace pt = boost::property_tree;

class QuietLogger : public ILogger
{
public:
	QuietLogger() : ILogger(LVL_ERR)
	{
	}
	void Error(const std::string&) const override
	{
	}
	void Warn(const std::string&) const override
	{
	}
	void Info(const std::string&) const override
	{
	}
	void Debug(const std::string&) const override
	{
	}
	void Trace(const std::string&) const override
	{
	}
};

NotificationMessage Message(const std::string& value = "true", bool property = true)
{
	NotificationMessage message;
	message.topic = "tns1:Device/Trigger/DigitalInput";
	message.utc_time = "2026-11-19T10:11:12.123Z";
	message.property_operation = property ? "Changed" : "";
	message.source_item_descriptions = {{"InputToken", "input&\"<0>"}};
	message.data_name = "LogicalState";
	message.data_value = value;
	return message;
}

class Generator : public IEventGenerator
{
public:
	Generator(boost::asio::io_context& context, const ILogger& logger, bool property = true)
			: IEventGenerator(3600, "test", context, logger), property_(property)
	{
	}
	void Emit(NotificationMessage message)
	{
		event_signal_(std::move(message));
	}
	std::deque<NotificationMessage> GenerateSynchronizationEvent() const override
	{
		if (!property_)
			return {};
		auto message = Message();
		message.property_operation = "Initialized";
		return {message};
	}
	auto Deadline() const
	{
		return alarm_timer_.expiry();
	}

private:
	bool property_;
};

struct Fixture
{
	QuietLogger logger;
	std::shared_ptr<osrv::SystemJournal> journal = std::make_shared<osrv::SystemJournal>();
	std::shared_ptr<osrv::DetectorControls> controls = std::make_shared<osrv::DetectorControls>();
	std::shared_ptr<EventSource> source = std::make_shared<EventSource>(logger, journal, controls);
	std::shared_ptr<Generator> property = std::make_shared<Generator>(source->GetIoContext(), logger);
	std::shared_ptr<Generator> transient = std::make_shared<Generator>(source->GetIoContext(), logger, false);
	explicit Fixture(EventSource::PropertySnapshot snapshot = {})
	{
		source->AddGenerator(property);
		source->AddGenerator(transient);
		if (snapshot)
			source->AddPropertySnapshot(std::move(snapshot));
		source->Run();
	}
	void Emit(NotificationMessage message)
	{
		source->Invoke([this, message = std::move(message)]() { property->Emit(message); });
	}
	std::deque<NotificationMessage> Pull(const std::shared_ptr<PullPoint>& point, std::size_t limit = 50)
	{
		std::promise<std::deque<NotificationMessage>> promise;
		auto result = promise.get_future();
		source->Invoke([&]() {
			point->PullMessages([&](const auto&, auto&& messages, const auto&) { promise.set_value(std::move(messages)); },
													nullptr, std::chrono::nanoseconds::zero(), limit);
		});
		return result.get();
	}
};
struct FilteredSnapshotFixture : Fixture
{
	FilteredSnapshotFixture() : Fixture([] {
		auto excluded = Message();
		excluded.topic = "tns1:RecordingConfig/JobState";
		excluded.property_operation = "Initialized";
		return std::vector{excluded};
	})
	{
	}
};
} // namespace

BOOST_AUTO_TEST_SUITE(SharedEvents)

BOOST_FIXTURE_TEST_CASE(independent_pullpoints_and_metadata_receive_the_same_events, Fixture)
{
	NotificationsManager manager(logger, {}, source);
	auto metadata = source->Subscribe({}, false);
	auto deadline = source->Invoke([this]() { return property->Deadline(); });
	auto first = manager.CreatePullPoint();
	auto second = manager.CreatePullPoint();
	BOOST_TEST(first->GetSubscriptionReference() != second->GetSubscriptionReference());
	BOOST_TEST(Pull(first).front().property_operation == "Initialized");
	BOOST_TEST(Pull(second).front().property_operation == "Initialized");
	source->Run();
	BOOST_CHECK(deadline == source->Invoke([this]() { return property->Deadline(); }));
	auto expected = Message("same-event");
	Emit(expected);
	BOOST_CHECK(serialize_notification(Pull(first).front()) == serialize_notification(expected));
	BOOST_CHECK(serialize_notification(Pull(second).front()) == serialize_notification(expected));
	auto received = metadata->Take(10);
	BOOST_REQUIRE_EQUAL(received.messages.size(), 1);
	BOOST_CHECK(serialize_notification(*received.messages.front()) == serialize_notification(expected));
	manager.Unsubscribe(first->GetSubscriptionReference());
	BOOST_CHECK_THROW(manager.SetSynchronizationPoint(first->GetSubscriptionReference()), std::runtime_error);
	Emit(Message("next"));
	BOOST_TEST(Pull(second).front().data_value == "next");
	BOOST_TEST(metadata->Take(10).messages.front()->data_value == "next");
	BOOST_CHECK(deadline == source->Invoke([this]() { return property->Deadline(); }));
}

BOOST_FIXTURE_TEST_CASE(synchronization_preserves_transients_and_message_limit_leaves_remainder, Fixture)
{
	NotificationsManager manager(logger, {}, source);
	auto point = manager.CreatePullPoint();
	Pull(point);
	Emit(Message("passage", false));
	manager.SetSynchronizationPoint(point->GetSubscriptionReference());
	auto first = Pull(point, 1);
	BOOST_REQUIRE_EQUAL(first.size(), 1);
	BOOST_TEST(first.front().data_value == "passage");
	BOOST_TEST(first.front().property_operation.empty());
	auto snapshot = Pull(point, 1);
	BOOST_REQUIRE_EQUAL(snapshot.size(), 1);
	BOOST_TEST(snapshot.front().property_operation == "Initialized");
	BOOST_TEST(Pull(point).empty());
}

BOOST_FIXTURE_TEST_CASE(slow_reader_is_bounded_and_loss_is_recoverable_without_affecting_fast_reader, Fixture)
{
	auto slow = source->Subscribe({2, 100000}, false);
	auto fast = source->Subscribe({}, false);
	for (int index = 0; index < 4; ++index)
	{
		Emit(Message(std::to_string(index)));
		auto received = fast->Take(10);
		BOOST_REQUIRE_EQUAL(received.messages.size(), 1);
		BOOST_TEST(received.messages.front()->data_value == std::to_string(index));
		BOOST_TEST(received.dropped == 0);
	}
	auto batch = slow->Take(10);
	BOOST_TEST(batch.dropped == 2);
	BOOST_TEST(batch.needs_synchronization);
	BOOST_REQUIRE_EQUAL(batch.messages.size(), 2);
	BOOST_TEST(batch.messages.front()->data_value == "2");
	source->Synchronize(slow);
	auto snapshot = slow->Take(10);
	BOOST_TEST(!snapshot.needs_synchronization);
	BOOST_REQUIRE_EQUAL(snapshot.messages.size(), 1);
	BOOST_TEST(snapshot.messages.front()->property_operation == "Initialized");
}

BOOST_FIXTURE_TEST_CASE(byte_limits_oversized_events_and_incomplete_snapshots_report_loss, Fixture)
{
	auto size = notification_size(Message());
	auto queue = source->Subscribe({10, size * 2}, false);
	Emit(Message(std::string(size * 3, 'x')));
	auto oversized = queue->Take(10);
	BOOST_TEST(oversized.messages.empty());
	BOOST_TEST(oversized.dropped == 1);
	BOOST_TEST(oversized.needs_synchronization);
	Emit(Message());
	Emit(Message());
	Emit(Message());
	auto batch = queue->Take(10);
	BOOST_TEST(batch.messages.size() == 2);
	BOOST_TEST(batch.dropped == 1);
	auto tiny = source->Subscribe({1, 1});
	BOOST_TEST(tiny->NeedsSynchronization());
	BOOST_TEST(tiny->Take(1).dropped == 1);
}

BOOST_FIXTURE_TEST_CASE(consumers_share_immutable_messages_and_wait_on_their_own_executor, Fixture)
{
	auto first = source->Subscribe({}, false);
	auto second = source->Subscribe({}, false);
	boost::asio::io_context consumer;
	int calls = 0;
	first->AsyncWait(consumer, [&]() { ++calls; });
	Emit(Message());
	Emit(Message());
	BOOST_TEST(calls == 0);
	consumer.poll();
	BOOST_TEST(calls == 1);
	BOOST_CHECK(first->Take(1).messages.front() == second->Take(1).messages.front());
	consumer.restart();
	first->AsyncWait(consumer, [&]() { ++calls; });
	first->CancelWait();
	consumer.poll();
	BOOST_TEST(calls == 1);
	consumer.restart();
	first->AsyncWait(consumer, [&]() { ++calls; });
	first->Close();
	consumer.poll();
	BOOST_TEST(calls == 1);
	Emit(Message());
	BOOST_TEST(first->Take(10).messages.empty());
	BOOST_TEST(!second->Take(10).messages.empty());
}

BOOST_AUTO_TEST_CASE(subscription_references_match_complete_paths)
{
	BOOST_TEST(!compare_subscription_references("http://host/onvif/event_service/s10", "onvif/event_service/s1"));
	BOOST_TEST(!compare_subscription_references("http://host/onvif/event_service/s1/extra", "onvif/event_service/s1"));
	BOOST_TEST(!compare_subscription_references("http://host/xonvif/event_service/s1", "onvif/event_service/s1"));
	BOOST_TEST(compare_subscription_references("/onvif/event_service/s1", "onvif/event_service/s1"));
}

BOOST_AUTO_TEST_CASE(event_source_supplies_custom_namespace_bindings_to_transport_adapters)
{
	QuietLogger logger;
	auto source = std::make_shared<EventSource>(logger);
	source->SetNamespaces({{"vendor", "urn:osrv:metadata-test"}});
	auto message = Message();
	message.topic = "vendor:Device/Trigger/DigitalInput";
	auto xml = serialize_metadata({message}, source->Namespaces());
	BOOST_TEST(xml.find("xmlns:vendor=\"urn:osrv:metadata-test\"") != std::string::npos);
	source->Run();
	BOOST_CHECK_THROW(source->SetNamespaces({}), std::logic_error);
}

BOOST_FIXTURE_TEST_CASE(pending_pull_is_not_overwritten_and_closing_cancels_queued_wakes, Fixture)
{
	NotificationsManager manager(logger, {}, source);
	auto point = manager.CreatePullPoint();
	Pull(point);
	std::promise<void> completed;
	auto result = completed.get_future();
	source->Invoke([&]() {
		point->PullMessages([&](const auto&, auto&&, const auto&) { completed.set_value(); }, nullptr);
		BOOST_CHECK_THROW(point->PullMessages({}, nullptr), SubscriptionFault);
		point->Close();
	});
	result.get();
	Emit(Message());
	BOOST_TEST(source->Invoke([&]() { return point->IsClosed(); }));
}

BOOST_FIXTURE_TEST_CASE(subscription_expiration_is_independent_and_source_shutdown_closes_queues, Fixture)
{
	NotificationsManager manager(logger, {}, source);
	auto first = manager.CreatePullPoint();
	auto second = manager.CreatePullPoint();
	std::promise<void> expired;
	auto result = expired.get_future();
	source->Invoke([&]() {
		first->Renew(
				[&]() {
					first->Close();
					expired.set_value();
				},
				std::chrono::seconds(0));
	});
	result.get();
	BOOST_TEST(source->Invoke([&]() { return first->IsClosed(); }));
	BOOST_TEST(!source->Invoke([&]() { return second->IsClosed(); }));
	std::shared_ptr<EventSubscription> queue;
	{
		auto temporary = std::make_shared<EventSource>(logger);
		queue = temporary->Subscribe({}, false);
	}
	boost::asio::io_context receiver;
	bool called = false;
	queue->AsyncWait(receiver, [&]() { called = true; });
	receiver.poll();
	BOOST_TEST(!called);
}

BOOST_AUTO_TEST_CASE(subscription_faults_have_typed_details)
{
	for (const auto* name : {"wsrf-r:ResourceUnknownFault", "wsnt:UnableToGetMessagesFault"})
	{
		auto xml = serialize_subscription_fault({name, "Unavailable"});
		std::istringstream input(xml);
		pt::ptree parsed;
		pt::read_xml(input, parsed);
		BOOST_TEST(
				!parsed.get<std::string>(std::string("s:Envelope.s:Body.s:Fault.s:Detail.") + name + ".wsrf-bf:Timestamp")
						 .empty());
		std::ofstream(std::string(name).substr(std::string(name).find(':') + 1) + ".xml") << xml;
	}
}

BOOST_AUTO_TEST_CASE(notification_serialization_is_shared_escaped_and_preserves_structured_items)
{
	auto message = Message("A&B<\"", false);
	message.data_name.clear();
	message.data_simple_items = {{"Confidence", "0.9"}, {"Label", "A&B<\""}};
	pt::ptree item;
	item.put("<xmlattr>.Name", "Recognition");
	item.put("ext:Recognition.<xmlattr>.xmlns:ext", "urn:osrv:test");
	item.put("ext:Recognition.ext:Text", "Plate <123> & Face");
	message.data_element_items.push_back(item);
	auto soap = serialize_notification_messages({message}, "subscription");
	auto xml = serialize_metadata({message});
	std::istringstream input(xml);
	pt::ptree parsed;
	pt::read_xml(input, parsed);
	const auto& node = parsed.get_child("tt:MetadataStream.tt:Event.wsnt:NotificationMessage");
	BOOST_CHECK(node == soap.get_child("wsnt:NotificationMessage"));
	BOOST_TEST(node.get<std::string>("wsnt:Message.tt:Message.tt:Source.tt:SimpleItem.<xmlattr>.Value") == "input&\"<0>");
	const auto& data = node.get_child("wsnt:Message.tt:Message.tt:Data");
	BOOST_TEST(data.count("tt:SimpleItem") == 2);
	BOOST_TEST(data.get<std::string>("tt:ElementItem.ext:Recognition.ext:Text") == "Plate <123> & Face");
	BOOST_TEST(!node.get_optional<std::string>("wsnt:Message.tt:Message.<xmlattr>.PropertyOperation"));
	BOOST_TEST(xml.find("Envelope") == std::string::npos);
	// CTest's working directory is a build fixture. The pinned schema validator
	// consumes this independently generated artifact in the integration check.
	std::ofstream("stage2_metadata.xml") << xml;
	std::ofstream("stage2_metadata_empty.xml") << serialize_metadata({});
}

BOOST_FIXTURE_TEST_CASE(journal_receives_events_without_clients_and_survives_slow_consumer_overflow, Fixture)
{
	Emit(Message("before any clients"));
	auto slow = source->Subscribe({1, 4096}, false);
	for (unsigned index = 0; index < 10; ++index) Emit(Message(std::to_string(index)));
	auto batch = journal->Read(0, 100, {});
	BOOST_REQUIRE_EQUAL(batch.entries.size(), 11u);
	BOOST_TEST(batch.dropped == 0u);
	BOOST_TEST(batch.entries.front().message.find("before any clients") != std::string::npos);
	BOOST_TEST(slow->Take(100).dropped == 9u);
	// Reading either transport queue or journal cannot consume another reader's data.
	BOOST_TEST(journal->Read(0, 100, {}).entries.size() == 11u);
	BOOST_TEST(journal->Read(batch.cursor, 100, {}).entries.empty());
}

BOOST_FIXTURE_TEST_CASE(disabled_detectors_and_rules_do_not_publish_or_synchronize, Fixture)
{
	controls->Register("input", Message().topic, true);
	controls->Set("input", false);
	auto subscriber = source->Subscribe();
	BOOST_TEST(subscriber->Take(100).messages.empty());
	Emit(Message());
	BOOST_TEST(journal->Read(0, 100, {}).entries.empty());
	BOOST_TEST(subscriber->Take(100).messages.empty());
	controls->Set("input", true);
	Emit(Message());
	BOOST_TEST(subscriber->Take(100).messages.size() == 1u);
	auto rule = Message();
	rule.analytics_configuration = "configA";
	rule.source_item_descriptions = {{"Rule", "sameName"}};
	controls->SetRule("configA", "sameName", false);
	Emit(rule);
	BOOST_TEST(subscriber->Take(100).messages.empty());
	rule.analytics_configuration = "configB";
	Emit(rule);
	BOOST_TEST(subscriber->Take(100).messages.size() == 1u);
	controls->Set("rules", false);
	Emit(rule);
	BOOST_TEST(subscriber->Take(100).messages.empty());
	controls->Set("rules", true);
	controls->ForgetRule("configA", "sameName");
	rule.analytics_configuration = "configA";
	Emit(rule);
	BOOST_TEST(subscriber->Take(100).messages.size() == 1u);
}


BOOST_AUTO_TEST_CASE(manual_step_uses_generator_with_auto_off_and_cancels_old_timer)
{
	QuietLogger logger;
	auto controls = std::make_shared<osrv::DetectorControls>();
	controls->Register("MotionAlarm", "motion", true);
	auto journal = std::make_shared<osrv::SystemJournal>();
	auto source = std::make_shared<EventSource>(logger, journal, controls);
	class InspectableMotion : public MotionAlarmEventGenerator
	{
	public:
		using MotionAlarmEventGenerator::MotionAlarmEventGenerator;
		auto Deadline() const { return alarm_timer_.expiry(); }
	};
	auto generator = std::make_shared<InspectableMotion>("source", 3600, "motion", source->GetIoContext(), logger);
	source->AddGenerator(generator);
	source->ConfigureDetector("MotionAlarm", 3600, false, true);
	source->Run();
	auto client = source->Subscribe({}, false);
	source->GenerateOnce("MotionAlarm");
	auto first = client->Take(100);
	BOOST_REQUIRE_EQUAL(first.messages.size(), 1u);
	BOOST_TEST(first.messages.front()->data_value == "true");
	source->GenerateOnce("MotionAlarm");
	auto second = client->Take(100);
	BOOST_REQUIRE_EQUAL(second.messages.size(), 1u);
	BOOST_TEST(second.messages.front()->data_value == "false");
	BOOST_TEST(journal->Read(0, 100, {}).entries.size() == 2u);
	source->ConfigureDetector("MotionAlarm", 3600, true, true);
	const auto deadline = source->Invoke([&]() { return generator->Deadline(); });
	source->GenerateOnce("MotionAlarm");
	BOOST_TEST(source->Invoke([&]() { return generator->Deadline() == deadline; }));
	BOOST_REQUIRE_EQUAL(client->Take(100).messages.size(), 1u);
	source->ConfigureDetector("MotionAlarm", 1, true, true);
	source->ConfigureDetector("MotionAlarm", 3600, false, true);
	// A cancelled one-second callback must not restart automatic generation.
	std::promise<void> elapsed;
	boost::asio::steady_timer barrier(source->GetIoContext());
	source->Invoke([&]() {
		barrier.expires_after(std::chrono::milliseconds(1100));
		barrier.async_wait([&](const auto&) { elapsed.set_value(); });
	});
	elapsed.get_future().get();
	BOOST_TEST(client->Take(100).messages.empty());
	source->ConfigureDetector("MotionAlarm", 3600, false, false);
	BOOST_CHECK_THROW(source->GenerateOnce("MotionAlarm"), std::runtime_error);
	BOOST_TEST(client->Take(100).messages.empty());
	source->ConfigureDetector("MotionAlarm", 3600, false, true);
	source->GenerateOnce("MotionAlarm");
	BOOST_REQUIRE_EQUAL(client->Take(100).messages.size(), 1u);
	BOOST_CHECK_THROW(source->GenerateOnce("missing"), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(line_tracker_updates_between_rule_samples)
{
	using namespace std::chrono_literals;
	constexpr const char* video = "VideoSource0";
	constexpr const char* analytics = "AnalyticsConfig_0";
	constexpr const char* detectorId = "tt:LineDetector";
	pt::ptree profiles;
	pt::read_json("../../server_configs/media_profiles.config", profiles);
	auto rules = std::make_shared<utility::AnalyticsRules>(profiles, [](const auto&, const auto&) {});
	rules->Execute("CreateRules",
			"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
			"xmlns:tan='http://www.onvif.org/ver20/analytics/wsdl' xmlns:tt='http://www.onvif.org/ver10/schema'>"
			"<s:Body><tan:CreateRules><tan:ConfigurationToken>AnalyticsConfig_0</tan:ConfigurationToken>"
			"<tan:Rule Name='tracking-line' Type='tt:LineDetector'><tt:Parameters/></tan:Rule>"
			"</tan:CreateRules></s:Body></s:Envelope>");

	QuietLogger logger;
	auto controls = std::make_shared<osrv::DetectorControls>();
	auto source = std::make_shared<EventSource>(logger, nullptr, controls);
	auto generator = std::make_shared<LineDetectorEventGenerator>(rules, 30, source->GetIoContext(), logger);
	generator->SetVideoSource(video);
	source->AddGenerator(generator);
	auto client = source->Subscribe({}, false);
	auto scenes = rules->Scenes();
	auto latest = [&] { return scenes->Read(video, analytics, 0).frames.front(); };
	auto wait = [&](std::chrono::milliseconds duration) {
		std::promise<void> elapsed;
		boost::asio::steady_timer barrier(source->GetIoContext());
		source->Invoke([&] {
			barrier.expires_after(duration);
			barrier.async_wait([&](const auto&) { elapsed.set_value(); });
		});
		elapsed.get_future().get();
	};

	source->Run();
	wait(350ms);
	BOOST_REQUIRE(!scenes->Read(video, analytics, 0).frames.empty());
	const auto first = latest();
	wait(550ms);
	const auto observations = scenes->Read(video, analytics, first->sequence).frames;
	BOOST_REQUIRE_GE(observations.size(), 2u);
	BOOST_TEST(observations.back()->utc_time > first->utc_time);
	BOOST_TEST(observations.back()->objects.front().x < first->objects.front().x);
	BOOST_TEST(observations.back()->objects.front().x > -0.75);
	BOOST_TEST(client->Take(100).messages.empty());

	const auto crossing = source->Invoke([&] {
		for (int step = 0; step < 3; ++step)
			source->GenerateOnce(detectorId, {}, {}, video);
		return latest();
	});
	const auto crossed = client->Take(100).messages;
	BOOST_REQUIRE_EQUAL(crossed.size(), 1u);
	BOOST_TEST(crossing->objects.front().x == 0.25);
	BOOST_TEST(crossing->objects.front().id == first->objects.front().id);
	BOOST_TEST(crossing->objects.front().id == crossed.front()->data_value);
	BOOST_TEST(crossing->utc_time == crossed.front()->utc_time);

	const auto before = source->Invoke([&] {
		for (int step = 0; step < 3; ++step)
			source->GenerateOnce(detectorId, {}, {}, video);
		source->ConfigureDetector(detectorId, 1, false, true, video);
		return latest();
	});
	wait(1300ms);
	const auto after = scenes->Read(video, analytics, before->sequence).frames;
	BOOST_REQUIRE_GE(after.size(), 3u);
	BOOST_TEST(after.front()->objects.front().x < before->objects.front().x);
	BOOST_TEST(std::any_of(after.begin(), after.end(), [](const auto& frame) {
		return frame->objects.front().x == -0.25;
	}));
	BOOST_TEST(after.back()->objects.front().id == first->objects.front().id);
	BOOST_TEST(client->Take(100).messages.empty());

	source->Invoke([&] { generator->Stop(); });
	const auto stopped = latest();
	wait(450ms);
	BOOST_TEST(latest()->sequence == stopped->sequence);
	generator.reset();
	source.reset();
}

BOOST_AUTO_TEST_CASE(manual_rule_step_is_scoped_and_respects_rule_and_parent_gates)
{
	QuietLogger logger;
	auto controls = std::make_shared<osrv::DetectorControls>();
	controls->Register("tt:Test", "test", true);
	auto source = std::make_shared<EventSource>(logger, nullptr, controls);
	class RuleGenerator : public IEventGenerator
	{
	public:
		RuleGenerator(boost::asio::io_context& io, const ILogger& logger) : IEventGenerator(3600, "test", io, logger) {}
		std::deque<NotificationMessage> GenerateSynchronizationEvent() const override { return {}; }
		void generate_event() override
		{
			for (const auto* configuration : {"A", "B"})
				for (const auto* name : {"one", "two"})
				{
					auto message = Message();
					message.topic = "test";
					message.analytics_configuration = configuration;
					message.source_item_descriptions = {{"Rule", name}};
					event_signal_(message);
				}
		}
	};
	source->AddGenerator(std::make_shared<RuleGenerator>(source->GetIoContext(), logger));
	source->ConfigureDetector("tt:Test", 3600, false, true);
	source->Run();
	auto client = source->Subscribe({}, false);
	source->GenerateOnce("tt:Test", "A", "one");
	auto batch = client->Take(100);
	BOOST_REQUIRE_EQUAL(batch.messages.size(), 1u);
	BOOST_TEST(batch.messages.front()->analytics_configuration == "A");
	controls->SetRule("A", "one", false);
	BOOST_CHECK_THROW(source->GenerateOnce("tt:Test", "A", "one"), std::runtime_error);
	controls->SetRule("A", "one", true);
	controls->Set("rules", false);
	BOOST_CHECK_THROW(source->GenerateOnce("tt:Test", "A", "one"), std::runtime_error);
	BOOST_TEST(client->Take(100).messages.empty());
}


BOOST_FIXTURE_TEST_CASE(filtered_subscriptions_skip_backlog_and_excluded_snapshots_during_recovery, FilteredSnapshotFixture)
{
	auto excluded = Message();
	excluded.topic = "tns1:RecordingConfig/JobState";
	auto filtered = source->Subscribe({1, 4096}, true, [topic = Message().topic](const auto& candidate) {
		return candidate == topic;
	});
	auto all = source->Subscribe();
	auto initial = filtered->Take(1);
	BOOST_REQUIRE_EQUAL(initial.messages.size(), 1);
	BOOST_TEST(initial.messages.front()->topic == Message().topic);
	BOOST_TEST(initial.dropped == 0u);
	BOOST_TEST(all->Take(10).messages.size() == 2u);

	Emit(Message("transient", false));
	for (int index = 0; index < 3; ++index)
		Emit(excluded);
	source->Synchronize(filtered);
	auto backlog = filtered->Take(1);
	BOOST_REQUIRE_EQUAL(backlog.messages.size(), 1);
	BOOST_TEST(backlog.messages.front()->data_value == "transient");
	BOOST_TEST(backlog.dropped == 0u);
	BOOST_TEST(backlog.needs_synchronization);

	Emit(Message("old"));
	Emit(Message("new"));
	BOOST_TEST(filtered->Take(1).dropped == 1u);
	source->Synchronize(filtered);
	auto recovered = filtered->Take(1);
	BOOST_REQUIRE_EQUAL(recovered.messages.size(), 1);
	BOOST_TEST(recovered.messages.front()->topic == Message().topic);
	BOOST_TEST(recovered.messages.front()->property_operation == "Initialized");
	BOOST_TEST(recovered.dropped == 0u);
	BOOST_TEST(!recovered.needs_synchronization);
}

BOOST_FIXTURE_TEST_CASE(filtered_pull_waits_for_matching_traffic_after_renewal, Fixture)
{
	NotificationsManager manager(logger, {}, source);
	auto point = manager.CreatePullPoint([topic = Message().topic](const auto& candidate) {
		return candidate == topic;
	});
	BOOST_REQUIRE_EQUAL(Pull(point, 1).size(), 1);
	std::promise<std::deque<NotificationMessage>> promise;
	auto result = promise.get_future();
	source->Invoke([&]() {
		point->Renew([] {});
		point->PullMessages([&](const auto&, auto&& messages, const auto&) { promise.set_value(std::move(messages)); },
				nullptr, std::chrono::seconds(2), 1);
	});
	auto excluded = Message("excluded");
	excluded.topic = "tns1:RecordingConfig/CreateRecording";
	Emit(excluded);
	source->Invoke([] {});
	BOOST_CHECK(result.wait_for(std::chrono::seconds(0)) == std::future_status::timeout);
	Emit(Message("matching"));
	auto received = result.get();
	BOOST_REQUIRE_EQUAL(received.size(), 1);
	BOOST_TEST(received.front().data_value == "matching");
	BOOST_TEST(Pull(point).empty());
}

BOOST_FIXTURE_TEST_CASE(fractional_pull_times_out_and_zero_polls_preserve_backlog, Fixture)
{
	using namespace std::chrono;
	NotificationsManager manager(logger, {}, source);
	auto point = manager.CreatePullPoint();
	BOOST_REQUIRE_EQUAL(Pull(point, 1).size(), 1);
	auto completed = std::make_shared<std::promise<std::pair<steady_clock::time_point, bool>>>();
	auto result = completed->get_future();
	const auto start = steady_clock::now();
	source->Invoke([&]() {
		point->PullMessages([completed](const auto&, auto&& messages, const auto&) {
			completed->set_value({steady_clock::now(), messages.empty()});
		}, nullptr, milliseconds(180));
	});
	BOOST_REQUIRE(result.wait_for(seconds(2)) == std::future_status::ready);
	const auto [deadline, empty] = result.get();
	BOOST_TEST(empty);
	BOOST_CHECK(deadline - start >= milliseconds(180));

	Emit(Message("first"));
	Emit(Message("second"));
	auto first = Pull(point, 1);
	auto second = Pull(point, 1);
	BOOST_REQUIRE_EQUAL(first.size(), 1);
	BOOST_REQUIRE_EQUAL(second.size(), 1);
	BOOST_TEST(first.front().data_value == "first");
	BOOST_TEST(second.front().data_value == "second");
	BOOST_TEST(Pull(point, 1).empty());
}

BOOST_AUTO_TEST_SUITE_END()
