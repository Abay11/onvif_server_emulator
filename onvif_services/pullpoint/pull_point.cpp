#include "pull_point.h"
#include "../event_service.h"
#include "../../utility/HttpHelper.h"
#include "../../utility/SoapHelper.h"
#include "event_generators.h"

#include <boost/property_tree/xml_parser.hpp>

#include <algorithm>
#include <sstream>
#include <regex>
#include <boost/algorithm/string/trim.hpp>

namespace osrv::event
{
std::string serialize_subscription_fault(const SubscriptionFault& fault)
{
	boost::property_tree::ptree root;
	auto& envelope = root.put_child("s:Envelope", {});
	envelope.put("<xmlattr>.xmlns:s", "http://www.w3.org/2003/05/soap-envelope");
	envelope.put("<xmlattr>.xmlns:wsnt", "http://docs.oasis-open.org/wsn/b-2");
	envelope.put("<xmlattr>.xmlns:wsrf-r", "http://docs.oasis-open.org/wsrf/r-2");
	envelope.put("<xmlattr>.xmlns:wsrf-bf", "http://docs.oasis-open.org/wsrf/bf-2");
	envelope.put("<xmlattr>.xmlns:wsa", "http://www.w3.org/2005/08/addressing");
	envelope.put("s:Header.wsa:Action", "http://www.w3.org/2005/08/addressing/soap/fault");
	envelope.put("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
	envelope.put("s:Body.s:Fault.s:Code.s:Value", fault.element.empty() ? "s:Sender" : "s:Receiver");
	envelope.put("s:Body.s:Fault.s:Reason.s:Text", fault.what());
	envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
	if (!fault.element.empty())
	{
		auto& detail = envelope.put_child("s:Body.s:Fault.s:Detail." + fault.element, {});
		detail.put("wsrf-bf:Timestamp", utility::datetime::system_utc_datetime());
		if (!fault.minimum_time.empty())
			detail.put("wsnt:MinimumTime", fault.minimum_time);
		if (!fault.maximum_time.empty())
			detail.put("wsnt:MaximumTime", fault.maximum_time);
		for (const auto& [uri, local] : fault.unknown_filters)
		{
			auto& filter = detail.add("wsnt:UnknownFilter", uri.empty() ? local : "filter:" + local);
			if (!uri.empty())
				filter.put("<xmlattr>.xmlns:filter", uri);
		}
	}
	std::ostringstream output;
	boost::property_tree::write_xml(output, root);
	return output.str();
}

namespace
{
constexpr auto DefaultLease = std::chrono::seconds(60);
constexpr auto MaximumLease = std::chrono::days(365);

SubscriptionDeadline DeadlineAfter(std::chrono::nanoseconds duration)
{
	const auto now = boost::posix_time::microsec_clock::universal_time();
	const auto lease = std::chrono::ceil<std::chrono::microseconds>(duration);
	return {SubscriptionDeadline::Clock::now() + lease, now, now + boost::posix_time::microseconds(lease.count())};
}
}

SubscriptionDeadline ResolveSubscriptionDeadline(const std::optional<std::string>& requested, bool renew)
{
	if (!requested)
		return DeadlineAfter(DefaultLease);

	const auto value = boost::trim_copy(*requested);
	const auto steady = SubscriptionDeadline::Clock::now();
	const auto utc = boost::posix_time::microsec_clock::universal_time();
	try
	{
		if (value.size() > 128)
			throw std::invalid_argument("Termination time is too long");
		auto target = utc;
		if (value.starts_with('P'))
		{
			const auto duration = std::chrono::ceil<std::chrono::microseconds>(ParseFixedDuration(value, MaximumLease));
			target += boost::posix_time::microseconds(duration.count());
		}
		else
		{
			static const std::regex utcFormat(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T([01][0-9]|2[0-3]):[0-5][0-9]:[0-5][0-9](\.[0-9]+)?Z$)");
			if (!std::regex_match(value, utcFormat))
				throw std::invalid_argument("Expected a duration or UTC dateTime");
			target = boost::posix_time::from_iso_extended_string(value.substr(0, value.size() - 1));
		}
		const auto duration = std::chrono::microseconds((target - utc).total_microseconds());
		if (duration <= std::chrono::microseconds::zero() || duration > MaximumLease)
			throw std::out_of_range("Termination time outside supported range");
		return {steady + duration, utc, target};
	}
	catch (const std::exception&)
	{
		SubscriptionFault fault(renew ? "wsnt:UnacceptableTerminationTimeFault" :
				"wsnt:UnacceptableInitialTerminationTimeFault", "Unacceptable subscription termination time");
		fault.minimum_time = utility::datetime::posix_datetime_to_utc(utc + boost::posix_time::microseconds(1));
		fault.maximum_time = utility::datetime::posix_datetime_to_utc(utc + boost::gregorian::days(MaximumLease.count()));
		throw fault;
	}
}

PullPoint::PullPoint(std::string reference, std::shared_ptr<EventSource> source, const ILogger& logger,
		TopicPredicate predicate, ContentPredicate content)
		: logger_(logger), source_(std::move(source)), subscription_(source_->Subscribe({}, true, std::move(predicate), std::move(content))),
			reference_(std::move(reference)), wait_timer_(source_->GetIoContext()), expiry_timer_(source_->GetIoContext()),
			current_time_(boost::posix_time::microsec_clock::universal_time())
{
}

PullPoint::~PullPoint()
{
	Close();
}

std::string PullPoint::GetSubscriptionReference() const
{
	return reference_;
}
std::string PullPoint::GetLastRenew() const
{
	return source_->Invoke([this]() { return utility::datetime::posix_datetime_to_utc(current_time_); });
}
std::string PullPoint::GetTerminationTime() const
{
	return source_->Invoke([this]() { return utility::datetime::posix_datetime_to_utc(termination_time_); });
}

void PullPoint::PullMessages(pull_messages_handler_t handler, std::shared_ptr<HttpServer::Response> response,
														 std::chrono::nanoseconds timeout, std::size_t limit)
{
	if (closed_)
		throw std::runtime_error("Subscription is closed");
	if (handler_)
		throw SubscriptionFault("wsnt:UnableToGetMessagesFault", "A PullMessages request is already pending");
	if (timeout < std::chrono::nanoseconds::zero() || !limit)
		throw std::invalid_argument("PullMessages timeout and message limit are invalid");
	handler_ = std::move(handler);
	response_ = std::move(response);
	message_limit_ = std::min(limit, EventQueueLimits{}.messages);
	auto weak = weak_from_this();
	const auto generation = ++pull_generation_;
	WaitForNotifications();
	wait_timer_.expires_after(std::chrono::ceil<boost::asio::steady_timer::duration>(timeout));
	wait_timer_.async_wait([weak, generation](const boost::system::error_code& error) {
		if (!error)
			if (auto self = weak.lock(); self && self->pull_generation_ == generation)
				self->Respond(true);
	});
}

void PullPoint::WaitForNotifications()
{
	subscription_->AsyncWait(source_->GetIoContext(), [weak = weak_from_this()]() {
		if (auto self = weak.lock())
			self->Respond();
	});
}

void PullPoint::Respond(bool timed_out)
{
	if (!handler_)
		return;
	if (!closed_ && subscription_->NeedsSynchronization())
		source_->Synchronize(subscription_);
	auto batch = subscription_->Take(message_limit_);
	if (batch.dropped)
		logger_.Warn("PullPoint queue lost " + std::to_string(batch.dropped) + " notifications: " + reference_);
	if (batch.messages.empty() && !timed_out && !closed_)
	{
		WaitForNotifications();
		return;
	}
	std::deque<NotificationMessage> messages;
	for (const auto& message : batch.messages)
		messages.push_back(*message);
	subscription_->CancelWait();
	wait_timer_.cancel();
	auto handler = std::move(handler_);
	auto response = std::move(response_);
	handler(reference_, std::move(messages), std::move(response));
}

void PullPoint::SetSynchronizationPoint()
{
	// Append snapshots without erasing pending transient notifications.
	source_->Synchronize(subscription_);
}

void PullPoint::Renew(std::function<void()> expired, std::chrono::nanoseconds lease)
{
	SetDeadline(std::move(expired), DeadlineAfter(lease));
}

void PullPoint::SetDeadline(std::function<void()> expired, const SubscriptionDeadline& deadline)
{
	const auto generation = ++lease_generation_;
	current_time_ = deadline.current;
	termination_time_ = deadline.utc;
	expiry_timer_.expires_at(deadline.steady);
	expiry_timer_.async_wait([weak = weak_from_this(), generation, expired = std::move(expired)](const auto& error) {
		if (!error)
			if (auto self = weak.lock(); self && !self->closed_ && self->lease_generation_ == generation)
				expired();
	});
}

void PullPoint::KeepAlive(std::function<void()> expired, std::chrono::nanoseconds duration)
{
	const auto deadline = DeadlineAfter(duration);
	if (deadline.steady > expiry_timer_.expiry())
		SetDeadline(std::move(expired), deadline);
}

bool PullPoint::IsExpired() const
{
	return expiry_timer_.expiry() <= SubscriptionDeadline::Clock::now();
}

void PullPoint::Close()
{
	if (closed_)
		return;
	closed_ = true;
	subscription_->CancelWait();
	wait_timer_.cancel();
	expiry_timer_.cancel();
	if (handler_)
		Respond();
	subscription_->Close();
}

NotificationsManager::NotificationsManager(const ILogger& logger, const std::map<std::string, std::string>& namespaces,
																					 std::shared_ptr<EventSource> source)
		: logger_(logger), namespaces_(namespaces), source_(std::move(source))
{
}

NotificationsManager::~NotificationsManager()
{
	source_->Invoke([this]() {
		for (const auto& point : pullpoints_)
			point->Close();
		pullpoints_.clear();
	});
}

std::shared_ptr<PullPoint> NotificationsManager::Find(const std::string& reference)
{
	auto found = find_pullpoint(pullpoints_, reference);
	if (found != pullpoints_.end())
	{
		auto point = *found;
		if (!point->IsExpired())
			return point;
		Remove(point);
	}
	throw SubscriptionFault("wsrf-r:ResourceUnknownFault", "Invalid subscription reference");
}

void NotificationsManager::Remove(const std::shared_ptr<PullPoint>& point)
{
	point->Close();
	std::erase(pullpoints_, point);
}

std::function<void()> NotificationsManager::ExpiryCallback(const std::shared_ptr<PullPoint>& point)
{
	return [this, weak = std::weak_ptr(point)]() {
		if (auto expired = weak.lock())
			Remove(expired);
	};
}

std::shared_ptr<PullPoint> NotificationsManager::CreatePullPoint(TopicPredicate predicate,
		const std::optional<std::string>& termination, ContentPredicate content)
{
	return source_->Invoke([this, &termination, predicate = std::move(predicate), content = std::move(content)]() mutable {
		const auto deadline = ResolveSubscriptionDeadline(termination);
		auto existing = pullpoints_;
		for (const auto& point : existing)
			if (point->IsExpired())
				Remove(point);
		if (pullpoints_.size() >= MaxPullPoints)
			throw SubscriptionFault("wsnt:SubscribeCreationFailedFault", "PullPoint capacity reached");
		auto reference = "onvif/event_service/s" + std::to_string(next_id_++);
		auto point = std::make_shared<PullPoint>(reference, source_, logger_, std::move(predicate), std::move(content));
		point->SetDeadline(ExpiryCallback(point), deadline);
		pullpoints_.push_back(point);
		return point;
	});
}

void NotificationsManager::PullMessages(std::shared_ptr<HttpServer::Response> response, const std::string& reference,
																				const std::string& message_id, std::chrono::nanoseconds timeout,
																				int limit)
{
	source_->Invoke([this, response, reference, message_id, timeout, limit]() {
		auto point = Find(reference);
		if (limit <= 0)
			throw std::invalid_argument("MessageLimit must be positive");
		point->PullMessages(
				[this, weak = std::weak_ptr(point), message_id, timeout](const std::string& reference, std::deque<NotificationMessage>&& events,
													 std::shared_ptr<HttpServer::Response> response) {
					auto point = weak.lock();
					if (!point || point->IsClosed())
					{
						response->write(SimpleWeb::StatusCode::server_error_internal_server_error,
														serialize_subscription_fault({"wsrf-r:ResourceUnknownFault", "Subscription closed"}),
														{{"Content-Type", "application/soap+xml; charset=utf-8"}});
						return;
					}
					point->KeepAlive(ExpiryCallback(point), std::max<std::chrono::nanoseconds>(DefaultLease, timeout));
					do_pullmessages_response(reference, message_id, std::move(events), std::move(response));
				},
				response, timeout, static_cast<std::size_t>(limit));
		point->KeepAlive(ExpiryCallback(point), DefaultLease + timeout);
	});
}

void NotificationsManager::SetSynchronizationPoint(const std::string& reference)
{
	source_->Invoke([this, reference]() { Find(reference)->SetSynchronizationPoint(); });
}

void NotificationsManager::Unsubscribe(const std::string& reference)
{
	source_->Invoke([this, reference]() {
		Remove(Find(reference));
	});
}

void NotificationsManager::Renew(std::shared_ptr<HttpServer::Response> response, const std::string& reference,
																 const std::string& message_id, const std::optional<std::string>& termination)
{
	source_->Invoke([this, response, reference, message_id, &termination]() {
		auto point = Find(reference);
		point->SetDeadline(ExpiryCallback(point), ResolveSubscriptionDeadline(termination, true));
		auto envelope = utility::soap::getEnvelopeTree(namespaces_);
		if (!message_id.empty())
			envelope.put("s:Header.wsa:RelatesTo", message_id);
		envelope.put("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
		envelope.put("s:Header.wsa:Action", "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/RenewResponse");
		envelope.put("s:Body.wsnt:RenewResponse.wsnt:TerminationTime", point->GetTerminationTime());
		envelope.put("s:Body.wsnt:RenewResponse.wsnt:CurrentTime", point->GetLastRenew());
		boost::property_tree::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream output;
		boost::property_tree::write_xml(output, root);
		utility::http::fillResponseWithHeaders(*response, output.str());
	});
}

void NotificationsManager::Run()
{
	source_->Run();
}
void NotificationsManager::AddGenerator(std::shared_ptr<IEventGenerator> generator)
{
	source_->AddGenerator(std::move(generator));
}
boost::asio::io_context& NotificationsManager::GetIoContext()
{
	return source_->GetIoContext();
}

void NotificationsManager::do_pullmessages_response(const std::string& subscr_ref, const std::string& msg_id,
																										std::deque<NotificationMessage>&& events,
																										std::shared_ptr<HttpServer::Response> response)
{
	logger_.Debug("Sending PullPoint response with msg id: " + subscr_ref);

	/**
		PullMessagesResponse response format:
		CurrentTime
		TerminationTime
		NotificationMessage
	*/

	namespace pt = boost::property_tree;

	pt::ptree analytics_configs;
	auto envelope_tree = utility::soap::getEnvelopeTree(namespaces_);

	if (!msg_id.empty())
		envelope_tree.add("s:Header.wsa:RelatesTo", msg_id);
	envelope_tree.add("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
	envelope_tree.add("s:Header.wsa:Action",
										"http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/PullMessagesResponse");

	pt::ptree response_node = serialize_notification_messages(events, subscr_ref);
	response_node.put("tet:TerminationTime", Find(subscr_ref)->GetTerminationTime());

	envelope_tree.add_child("s:Body.tet:PullMessagesResponse", response_node);

	pt::ptree root_tree;
	root_tree.put_child("s:Envelope", envelope_tree);

	utility::http::fillResponseWithHeaders(*response, write_notification_xml(root_tree));
}

bool compare_subscription_references(const std::string& full, const std::string& reference)
{
	if (full == reference || full == "/" + reference)
		return true;
	auto scheme = full.find("://");
	if (scheme == std::string::npos)
		return false;
	auto path = full.find('/', scheme + 3);
	return path != std::string::npos && full.substr(path) == "/" + reference;
}

boost::property_tree::ptree serialize_notification_messages(const std::deque<NotificationMessage>& messages,
																														const std::string& subscription_reference)
{
	boost::property_tree::ptree result;
	result.put("tet:CurrentTime", utility::datetime::system_utc_datetime());
	result.put("tet:TerminationTime",
						 utility::datetime::posix_datetime_to_utc(boost::posix_time::microsec_clock::universal_time() +
																											boost::posix_time::seconds(60)));
	for (const auto& message : messages)
		result.add_child("wsnt:NotificationMessage", serialize_notification(message));
	return result;
}

PullPoints_t::const_iterator find_pullpoint(const PullPoints_t& points, const std::string& reference)
{
	return std::find_if(points.begin(), points.end(), [&reference](const auto& point) {
		return compare_subscription_references(reference, point->GetSubscriptionReference());
	});
}
} // namespace osrv::event
