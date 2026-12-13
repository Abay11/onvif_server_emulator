#include "BasicNotification.h"

#include "EventSource.h"
#include "pullpoint/pull_point.h"
#include "../utility/SoapHelper.h"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <glib.h>
#include <set>

namespace osrv::event
{
namespace
{
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
using asio::ip::tcp;
using ptree = boost::property_tree::ptree;
using Namespaces = std::map<std::string, std::string>;
using Deadline = SubscriptionDeadline;
constexpr auto NotifyAction = "http://docs.oasis-open.org/wsn/bw-2/NotificationConsumer/Notify";
constexpr std::size_t MaxPushSubscriptions = 16;

struct Consumer
{
	std::string origin;
	std::string authority;
	std::string host;
	std::string port;
	std::string target;
	bool tls;
};

Consumer ParseConsumer(const std::string& address, bool originOnly = false)
{
	auto invalid = [] { return std::invalid_argument("Expected an HTTP(S) consumer URI with a valid authority"); };
	if (address.size() > 2048 || std::ranges::any_of(address, [](unsigned char ch) {
			return ch <= ' ' || ch == 127 || ch == '\\';
		}))
		throw invalid();
	const std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(
			g_uri_parse(address.c_str(), G_URI_FLAGS_ENCODED, nullptr), g_uri_unref);
	if (!uri || !g_uri_get_host(uri.get()) || g_uri_get_userinfo(uri.get()) || g_uri_get_fragment(uri.get()))
		throw invalid();
	const std::string scheme = g_uri_get_scheme(uri.get());
	const std::string host = g_uri_get_host(uri.get());
	const std::string path = g_uri_get_path(uri.get());
	const auto* query = g_uri_get_query(uri.get());
	const bool tls = scheme == "https";
	const auto port = g_uri_get_port(uri.get());
	if ((!tls && scheme != "http") || host.empty() || host.find('%') != std::string::npos ||
			port == 0 || (originOnly && ((!path.empty() && path != "/") || query)))
		throw invalid();

	const auto* authorityStart = address.c_str() + scheme.size() + 3;
	const auto authority = address.substr(scheme.size() + 3, std::string_view(authorityStart).find_first_of("/?"));
	if (authority.empty() || (host.find(':') != std::string::npos && authority.front() != '['))
		throw invalid();
	const std::unique_ptr<char, decltype(&g_free)> lowercase(g_ascii_strdown(host.c_str(), -1), g_free);
	const auto service = std::to_string(port == -1 ? (tls ? 443 : 80) : port);
	const auto origin = scheme + "://" + lowercase.get() + ":" + service;
	auto target = path.empty() ? std::string("/") : path;
	if (query)
		target += std::string("?") + query;
	return {origin, authority, host, service, std::move(target), tls};
}

template <typename Stream>
asio::awaitable<void> PostNotify(Stream& stream, const Consumer& endpoint, std::string xml)
{
	http::request<http::string_body> request(http::verb::post, endpoint.target, 11);
	request.set(http::field::host, endpoint.authority);
	request.set(http::field::content_type, std::string("application/soap+xml; charset=utf-8; action=\"") +
			NotifyAction + "\"");
	request.keep_alive(false);
	request.body() = std::move(xml);
	request.prepare_payload();
	co_await http::async_write(stream, request, asio::use_awaitable);
	beast::flat_buffer buffer;
	http::response_parser<http::empty_body> parser;
	parser.header_limit(16384);
	co_await http::async_read_header(stream, buffer, parser, asio::use_awaitable);
	if (parser.get().result_int() < 200 || parser.get().result_int() >= 300)
		throw std::runtime_error("Notification consumer returned HTTP " + std::to_string(parser.get().result_int()));
}

class Delivery : public std::enable_shared_from_this<Delivery>
{
public:
	Delivery(asio::io_context& io, ssl::context& tls, std::shared_ptr<EventSubscription> queue,
			const ILogger& logger, Consumer endpoint, std::string address, ptree referenceParameters, Namespaces namespaces)
		: io_(io), tls_(tls), queue_(std::move(queue)), logger_(logger), endpoint_(std::move(endpoint)),
			address_(std::move(address)), reference_parameters_(std::move(referenceParameters)),
			namespaces_(std::move(namespaces)), timer_(io) {}

	void Arm()
	{
		auto weak = weak_from_this();
		queue_->AsyncWait(io_, [weak] {
			if (auto self = weak.lock())
				self->SendReady();
		});
	}

	void Close()
	{
		queue_->Close();
		asio::post(io_, [self = shared_from_this()] {
			self->closed_ = true;
			self->cancel_.emit(asio::cancellation_type::terminal);
		});
	}

private:
	void SendReady()
	{
		if (closed_)
			return;
		auto batch = queue_->Take(32);
		if (batch.messages.empty())
		{
			Arm();
			return;
		}
		auto envelope = utility::soap::getEnvelopeTree(namespaces_);
		auto& header = envelope.get_child("s:Header");
		header.put("wsa:Action", NotifyAction);
		header.put("wsa:To", address_);
		for (const auto& parameter : reference_parameters_)
			header.push_back(parameter);
		auto& notify = envelope.put_child("s:Body.wsnt:Notify", {});
		for (const auto& message : batch.messages)
			notify.add_child("wsnt:NotificationMessage", serialize_notification(*message));
		ptree document;
		document.add_child("s:Envelope", envelope);

		auto self = shared_from_this();
		timer_.expires_after(std::chrono::seconds(5));
		timer_.async_wait([self](const auto& error) {
			if (!error)
				self->cancel_.emit(asio::cancellation_type::terminal);
		});
		asio::co_spawn(io_, Send(write_notification_xml(document)),
				asio::bind_cancellation_slot(cancel_.slot(), [self](std::exception_ptr error) {
					self->timer_.cancel();
					if (self->closed_)
						return;
					if (error)
						try { std::rethrow_exception(error); }
						catch (const std::exception& failure) {
							self->logger_.Warn(std::string("Notify delivery failed: ") + failure.what());
						}
					self->Arm();
				}));
	}

	asio::awaitable<void> Send(std::string xml)
	{
		tcp::resolver resolver(io_);
		auto addresses = co_await resolver.async_resolve(endpoint_.host, endpoint_.port, asio::use_awaitable);
		if (endpoint_.tls)
		{
			beast::ssl_stream<beast::tcp_stream> socket(io_, tls_);
			boost::system::error_code error;
			asio::ip::make_address(endpoint_.host, error);
			if (error && !SSL_set_tlsext_host_name(socket.native_handle(), endpoint_.host.c_str()))
				throw std::runtime_error("Could not set Notify TLS server name");
			socket.set_verify_callback(ssl::host_name_verification(endpoint_.host));
			co_await beast::get_lowest_layer(socket).async_connect(addresses, asio::use_awaitable);
			co_await socket.async_handshake(ssl::stream_base::client, asio::use_awaitable);
			co_await PostNotify(socket, endpoint_, std::move(xml));
		}
		else
		{
			beast::tcp_stream socket(io_);
			co_await socket.async_connect(addresses, asio::use_awaitable);
			co_await PostNotify(socket, endpoint_, std::move(xml));
		}
	}

	asio::io_context& io_;
	ssl::context& tls_;
	std::shared_ptr<EventSubscription> queue_;
	const ILogger& logger_;
	Consumer endpoint_;
	std::string address_;
	ptree reference_parameters_;
	Namespaces namespaces_;
	asio::steady_timer timer_;
	asio::cancellation_signal cancel_;
	bool closed_ = false;
};
}

struct BasicNotification::Impl
{
	struct Subscription
	{
		Subscription(asio::io_context& context, std::shared_ptr<EventSubscription> queue,
				std::shared_ptr<Delivery> delivery)
			: timer(context), queue(std::move(queue)), delivery(std::move(delivery)) {}
		asio::steady_timer timer;
		std::shared_ptr<EventSubscription> queue;
		std::shared_ptr<Delivery> delivery;
	};

	Impl(std::shared_ptr<EventSource> source, const ILogger& logger, const ptree& config, Namespaces namespaces)
		: source(std::move(source)), logger(logger), namespaces(std::move(namespaces))
	{
		for (const auto& [_, origin] : config.get_child("AllowedOrigins"))
			origins.insert(ParseConsumer(origin.data(), true).origin);
		if (origins.empty())
			throw std::invalid_argument("Enabled BasicNotification requires AllowedOrigins");
		tls.set_default_verify_paths();
		tls.set_verify_mode(ssl::verify_peer);
		worker = std::thread([this] { io.run(); });
	}

	~Impl()
	{
		source->Invoke([this] {
			lifetime.reset();
			for (auto& [_, subscription] : active)
				subscription.delivery->Close();
			active.clear();
		});
		io.stop();
		worker.join();
	}

	void Remove(const std::string& path)
	{
		auto found = active.find(path);
		if (found != active.end())
		{
			found->second.delivery->Close();
			active.erase(found);
		}
	}

	Subscription& Find(const std::string& path)
	{
		auto found = active.find(path);
		if (found != active.end() && found->second.timer.expiry() > Deadline::Clock::now())
			return found->second;
		Remove(path);
		throw SubscriptionFault("wsrf-r:ResourceUnknownFault", "Invalid notification subscription reference");
	}

	PushReference Renew(const std::string& path, Subscription& subscription, const Deadline& deadline)
	{
		subscription.timer.expires_at(deadline.steady);
		subscription.timer.async_wait([this, path, alive = std::weak_ptr(lifetime)](const auto& error) {
			if (!error && !alive.expired())
			{
				auto found = active.find(path);
				if (found != active.end() && found->second.timer.expiry() <= Deadline::Clock::now())
					Remove(path);
			}
		});
		return {path.substr(1), utility::datetime::posix_datetime_to_utc(deadline.current),
				utility::datetime::posix_datetime_to_utc(deadline.utc)};
	}

	std::shared_ptr<EventSource> source;
	const ILogger& logger;
	Namespaces namespaces;
	std::set<std::string> origins;
	ssl::context tls{ssl::context::tls_client};
	asio::io_context io{1};
	asio::executor_work_guard<asio::io_context::executor_type> work{io.get_executor()};
	std::thread worker;
	std::map<std::string, Subscription> active;
	std::uint64_t next_id = 0;
	std::shared_ptr<int> lifetime = std::make_shared<int>(0);
};

BasicNotification::BasicNotification(std::shared_ptr<EventSource> source, const ILogger& logger,
		const ptree& config, Namespaces namespaces)
	: impl_(std::make_unique<Impl>(std::move(source), logger, config, std::move(namespaces))) {}

BasicNotification::~BasicNotification() = default;

PushReference BasicNotification::Subscribe(const std::string& address, ptree parameters,
		const std::optional<std::string>& termination, TopicPredicate topic, ContentPredicate content)
{
	Consumer endpoint;
	try { endpoint = ParseConsumer(address); }
	catch (const std::invalid_argument& error) {
		throw SubscriptionFault("wsnt:SubscribeCreationFailedFault", error.what());
	}
	if (!impl_->origins.contains(endpoint.origin))
		throw SubscriptionFault("wsnt:SubscribeCreationFailedFault", "Notification consumer origin is disabled");
	return impl_->source->Invoke([&] {
		const auto deadline = ResolveSubscriptionDeadline(termination);
		for (auto entry = impl_->active.begin(); entry != impl_->active.end();)
		{
			const auto current = entry++;
			if (current->second.timer.expiry() <= Deadline::Clock::now())
				impl_->Remove(current->first);
		}
		if (impl_->active.size() >= MaxPushSubscriptions)
			throw SubscriptionFault("wsnt:SubscribeCreationFailedFault", "Notification subscription capacity reached");
		const auto path = "/onvif/event_service/n" + std::to_string(impl_->next_id++);
		auto queue = impl_->source->Subscribe({}, true, std::move(topic), std::move(content));
		auto delivery = std::make_shared<Delivery>(impl_->io, impl_->tls, queue, impl_->logger, std::move(endpoint),
				address, std::move(parameters), impl_->namespaces);
		auto [entry, inserted] = impl_->active.try_emplace(path, impl_->source->GetIoContext(), queue, delivery);
		auto result = impl_->Renew(path, entry->second, deadline);
		delivery->Arm();
		return result;
	});
}

PushReference BasicNotification::Renew(const std::string& path, const std::optional<std::string>& termination)
{
	return impl_->source->Invoke([&] {
		auto& subscription = impl_->Find(path);
		return impl_->Renew(path, subscription, ResolveSubscriptionDeadline(termination, true));
	});
}

void BasicNotification::Synchronize(const std::string& path)
{
	impl_->source->Invoke([&] { impl_->source->Synchronize(impl_->Find(path).queue); });
}

void BasicNotification::Unsubscribe(const std::string& path)
{
	impl_->source->Invoke([&] {
		impl_->Find(path);
		impl_->Remove(path);
	});
}
}
