#pragma once

#include "../../HttpServerFwd.h"
#include "../../Logger.h"
#include "../../HttpServer.h"
#include "../../utility/DateTime.hpp"
#include "../EventSource.h"

#include <optional>

namespace osrv::event
{
class SubscriptionFault : public std::runtime_error
{
public:
	SubscriptionFault(std::string element, const std::string& reason,
			std::vector<std::pair<std::string, std::string>> unknown_filters = {})
			: std::runtime_error(reason), element(std::move(element)), unknown_filters(std::move(unknown_filters))
	{
	}
	std::string minimum_time;
	std::string maximum_time;
	std::string element;
	std::vector<std::pair<std::string, std::string>> unknown_filters;
};
std::string serialize_subscription_fault(const SubscriptionFault& fault);

struct SubscriptionDeadline
{
	using Clock = boost::asio::steady_timer::clock_type;
	Clock::time_point steady;
	boost::posix_time::ptime current;
	boost::posix_time::ptime utc;
};

SubscriptionDeadline ResolveSubscriptionDeadline(const std::optional<std::string>& requested, bool renew = false);

class PullPoint : public std::enable_shared_from_this<PullPoint>
{
public:
	using pull_messages_handler_t =
			std::function<void(const std::string&, std::deque<NotificationMessage>&&, std::shared_ptr<HttpServer::Response>)>;
	PullPoint(std::string reference, std::shared_ptr<EventSource> source, const ILogger& logger,
			TopicPredicate predicate = {}, ContentPredicate content = {});
	~PullPoint();
	std::string GetSubscriptionReference() const;
	std::string GetLastRenew() const;
	std::string GetTerminationTime() const;
	void PullMessages(pull_messages_handler_t handler, std::shared_ptr<HttpServer::Response> response,
										std::chrono::nanoseconds timeout = std::chrono::seconds(60),
										std::size_t limit = 50);
	void SetSynchronizationPoint();
	void Renew(std::function<void()> expired, std::chrono::nanoseconds lease = std::chrono::seconds(60));
	void SetDeadline(std::function<void()> expired, const SubscriptionDeadline& deadline);
	void KeepAlive(std::function<void()> expired, std::chrono::nanoseconds duration);
	bool IsExpired() const;
	void Close();
	bool IsClosed() const
	{
		return closed_;
	}

private:
	void WaitForNotifications();
	void Respond(bool timed_out = false);
	const ILogger& logger_;
	std::shared_ptr<EventSource> source_;
	std::shared_ptr<EventSubscription> subscription_;
	std::string reference_;
	boost::asio::steady_timer wait_timer_;
	boost::asio::steady_timer expiry_timer_;
	boost::posix_time::ptime current_time_;
	boost::posix_time::ptime termination_time_;
	std::uint64_t lease_generation_ = 0;
	std::uint64_t pull_generation_ = 0;
	std::size_t message_limit_ = 50;
	bool closed_ = false;
	pull_messages_handler_t handler_;
	std::shared_ptr<HttpServer::Response> response_;
};

using PullPoints_t = std::vector<std::shared_ptr<PullPoint>>;

class NotificationsManager
{
public:
	NotificationsManager(const ILogger& logger, const std::map<std::string, std::string>& namespaces,
											 std::shared_ptr<EventSource> source);
	~NotificationsManager();
	std::shared_ptr<PullPoint> CreatePullPoint(TopicPredicate predicate = {},
			const std::optional<std::string>& termination = std::nullopt, ContentPredicate content = {});
	void PullMessages(std::shared_ptr<HttpServer::Response> response, const std::string& reference,
										const std::string& message_id, std::chrono::nanoseconds timeout, int limit);
	void SetSynchronizationPoint(const std::string& reference);
	void Unsubscribe(const std::string& reference);
	void Renew(std::shared_ptr<HttpServer::Response> response, const std::string& reference,
						 const std::string& message_id, const std::optional<std::string>& termination);
	void Run();
	void AddGenerator(std::shared_ptr<IEventGenerator> generator);
	boost::asio::io_context& GetIoContext();

private:
	std::shared_ptr<PullPoint> Find(const std::string& reference);
	void Remove(const std::shared_ptr<PullPoint>& point);
	std::function<void()> ExpiryCallback(const std::shared_ptr<PullPoint>& point);
	void do_pullmessages_response(const std::string& reference, const std::string& message_id,
																std::deque<NotificationMessage>&& events,
																std::shared_ptr<HttpServer::Response> response);
	const ILogger& logger_;
	std::map<std::string, std::string> namespaces_;
	std::shared_ptr<EventSource> source_;
	PullPoints_t pullpoints_;
	std::uint64_t next_id_ = 0;
};

bool compare_subscription_references(const std::string& full_reference, const std::string& reference);
boost::property_tree::ptree serialize_notification_messages(const std::deque<NotificationMessage>& messages,
																														const std::string& subscription_reference);
PullPoints_t::const_iterator find_pullpoint(const PullPoints_t& points, const std::string& reference);
} // namespace osrv::event
