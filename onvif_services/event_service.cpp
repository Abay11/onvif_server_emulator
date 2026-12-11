#include "../utility/ChannelTopology.h"
#include "../utility/RequestAuthentication.h"
#include "event_service.h"
#include "RecordingEvents.h"
#include "PtzEvents.h"

#include "../Logger.h"
#include "../Server.h"
#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"
#include "../utility/XmlParser.h"
#include "device_service.h"
#include "pullpoint/pull_point.h"
#include "pullpoint/event_generators.h"

#include "../utility/EventService.h"
#include "../utility/DateTime.hpp"
#include "../utility/DeviceIo.h"

#include "../HttpServer.h"
#include "../utility/TlsContext.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

#include <boost/algorithm/string/trim.hpp>

#include <array>
#include <charconv>
#include <map>
#include <set>
#include <vector>
#include <format>

using StringPairsList_t = std::vector<std::pair<std::string, std::string>>;

static ILogger* log_ = nullptr;

// this instance is required when handlers should be registered for a new PullPoint's subscriber
static osrv::HttpServer* http_server_intance = nullptr;

static const osrv::ServerConfigs* server_configs = nullptr;
static std::shared_ptr<utility::digest::IDigestSession> digest_session;

static std::unique_ptr<osrv::event::NotificationsManager> notifications_manager;

namespace pt = boost::property_tree;
static pt::ptree EVENT_CONFIGS_TREE;

static std::map<std::string, std::string> XML_NAMESPACES;

static std::string CONFIGS_PATH; // will be init with the service initialization
static const std::string EVENT_CONFIGS_FILE = "event.config";

// List of implemented methods of Events service port
const std::string GetEventProperties = "GetEventProperties";

namespace osrv
{
namespace event
{
std::chrono::nanoseconds ParsePullMessagesTimeout(std::string_view duration)
{
	constexpr auto whitespace = " \t\r\n";
	const auto first = duration.find_first_not_of(whitespace);
	const std::invalid_argument invalid("Timeout must be a non-negative fixed XML Schema duration");
	if (first == std::string_view::npos || duration[first] != 'P')
		throw invalid;
	duration = duration.substr(first + 1, duration.find_last_not_of(whitespace) - first);
	if (duration.empty())
		throw invalid;

	constexpr unsigned maxSeconds = MaxPullMessagesTimeout.count();
	constexpr std::array<unsigned, 6> secondsPerUnit{0, 0, 86400, 3600, 60, 1};
	unsigned seconds = 0;
	unsigned nanoseconds = 0;
	bool calendar = false;
	bool time = false;
	std::size_t nextUnit = 0;
	while (!duration.empty())
	{
		if (!time && duration.starts_with('T'))
		{
			duration.remove_prefix(1);
			time = true;
			nextUnit = 3;
		}
		const auto integerEnd = duration.find_first_not_of("0123456789");
		if (integerEnd == 0 || integerEnd == std::string_view::npos)
			throw invalid;
		unsigned count = 0;
		// Saturate without losing the distinction between malformed and over-limit durations.
		for (char digit : duration.substr(0, integerEnd))
			count = std::min(maxSeconds + 1, count * 10 + (digit - '0'));
		duration.remove_prefix(integerEnd);

		if (duration.starts_with('.'))
		{
			duration.remove_prefix(1);
			const auto fractionEnd = duration.find_first_not_of("0123456789");
			if (!time || fractionEnd == 0 || fractionEnd == std::string_view::npos || duration[fractionEnd] != 'S')
				throw invalid;
			const auto fraction = duration.substr(0, fractionEnd);
			unsigned place = 100000000;
			for (char digit : fraction.substr(0, 9))
			{
				nanoseconds += (digit - '0') * place;
				place /= 10;
			}
			// A positive remainder rounds up to the next tick, including sub-nanosecond waits.
			if (fraction.find_first_not_of('0', 9) != std::string_view::npos)
				++nanoseconds;
			duration.remove_prefix(fractionEnd);
		}

		const std::string_view units = time ? "HMS" : "YMD";
		const auto unit = units.find(duration.front());
		if (unit == std::string_view::npos)
			throw invalid;
		const auto index = unit + (time ? 3 : 0);
		if (index < nextUnit)
			throw invalid;
		nextUnit = index + 1;
		duration.remove_prefix(1);
		calendar |= secondsPerUnit[index] == 0 && count != 0;
		seconds = std::min(maxSeconds + 1, seconds + count * secondsPerUnit[index]);
	}

	if (calendar)
		throw invalid;
	if (seconds > maxSeconds || (seconds == maxSeconds && nanoseconds))
		throw std::out_of_range("Timeout exceeds the supported maximum");
	return std::chrono::seconds(seconds) + std::chrono::nanoseconds(nanoseconds);
}

static std::vector<utility::http::HandlerSP> handlers;
static std::vector<EventTopicDescription> additional_event_topics;

static std::vector<std::string> supported_topics;

namespace
{
constexpr char SoapNamespace[] = "http://www.w3.org/2003/05/soap-envelope";
constexpr char EventsNamespace[] = "http://www.onvif.org/ver10/events/wsdl";
constexpr char NotificationNamespace[] = "http://docs.oasis-open.org/wsn/b-2";
using Namespaces = std::map<std::string, std::string>;
const pt::ptree Empty;

void AddBindings(const pt::ptree& element, Namespaces& scope)
{
	for (const auto& [name, value] : element.get_child("<xmlattr>", Empty))
		if (name == "xmlns")
			scope[""] = value.data();
		else if (name.starts_with("xmlns:"))
			scope[name.substr(6)] = value.data();
}

std::pair<std::string, std::string> ElementName(const std::string& name, const Namespaces& scope)
{
	const auto colon = name.find(':');
	const auto binding = scope.find(colon == std::string::npos ? "" : name.substr(0, colon));
	return {binding == scope.end() ? "" : binding->second, name.substr(colon == std::string::npos ? 0 : colon + 1)};
}

template <typename Tree>
Tree* FindElement(Tree& parent, const char* uri, const char* local, Namespaces& scope, bool filter_request = true)
{
	Tree* found = nullptr;
	auto inherited = scope;
	for (auto& [name, node] : parent)
	{
		auto child_scope = inherited;
		AddBindings(node, child_scope);
		if (ElementName(name, child_scope) != std::pair<std::string, std::string>{uri, local})
			continue;
		if (found)
		{
			if (!filter_request)
				throw std::invalid_argument(std::string("Duplicate ") + local);
			throw SubscriptionFault("wsnt:InvalidFilterFault", std::string("Duplicate ") + local, {{uri, local}});
		}
		found = &node;
		scope = std::move(child_scope);
	}
	return found;
}
pt::ptree& StandardTopicNode(pt::ptree& parent, const Namespaces& scope, const char* local, bool root)
{
	constexpr auto topicNamespace = "http://www.onvif.org/ver10/topics";
	for (auto& [name, node] : parent)
	{
		auto childScope = scope;
		AddBindings(node, childScope);
		const auto [uri, element] = ElementName(name, childScope);
		if (element == local && (uri == topicNamespace || (!root && uri.empty())))
			return node;
	}
	return parent.add_child(root ? std::string("tns1:") + local : local, {});
}

void MergeIoTopics(pt::ptree& topicSet, Namespaces scope)
{
	for (const auto* prefix : {"tns1", "tt", "xsd", "wstop"})
		topicSet.put(std::string("<xmlattr>.xmlns:") + prefix, XML_NAMESPACES.at(prefix));
	AddBindings(topicSet, scope);
	auto& device = StandardTopicNode(topicSet, scope, "Device", true);
	AddBindings(device, scope);
	auto& trigger = StandardTopicNode(device, scope, "Trigger", false);
	AddBindings(trigger, scope);
	for (const auto& description : DeviceIoTopics())
	{
		EventPropertiesSerializer serializer(description.topic, description.source_properties,
				description.data_properties, description.is_property, description.data_elements);
		auto& node = StandardTopicNode(trigger, scope, serializer.Name().c_str(), false);
		const auto attributes = node.get_child("<xmlattr>", Empty);
		node = serializer.Ptree().get_child(serializer.Name());
		for (const auto& [key, value] : attributes)
			if (key == "xmlns" || key.starts_with("xmlns:"))
				node.put_child("<xmlattr>." + key, value);
	}
}

NotificationMessage IoMessage(bool relay, std::string_view token, bool active, const std::string& utc, bool initialized)
{
	NotificationMessage message;
	message.topic = relay ? RelayTopic : DigitalInputTopic;
	message.utc_time = utc;
	message.property_operation = initialized ? "Initialized" : "Changed";
	message.source_item_descriptions.emplace_back(relay ? "RelayToken" : "InputToken", token);
	message.data_name = "LogicalState";
	message.data_value = relay ? (active ? "active" : "inactive") : (active ? "true" : "false");
	return message;
}

void SetFilterDialects(pt::ptree& response, const Namespaces& scope)
{
	for (auto child = response.begin(); child != response.end();)
	{
		auto child_scope = scope;
		AddBindings(child->second, child_scope);
		auto [uri, local] = ElementName(child->first, child_scope);
		if ((uri == NotificationNamespace && local == "TopicExpressionDialect") ||
				(uri == EventsNamespace && (local == "MessageContentFilterDialect" || local == "ProducerPropertiesFilterDialect")))
			child = response.erase(child);
		else
			++child;
	}
	auto position = std::find_if(response.begin(), response.end(), [&](const auto& field) {
		auto child_scope = scope;
		AddBindings(field.second, child_scope);
		return ElementName(field.first, child_scope) ==
				std::pair<std::string, std::string>{EventsNamespace, "MessageContentSchemaLocation"};
	});
	for (const auto* dialect : {ConcreteTopicDialect, ConcreteSetTopicDialect})
	{
		pt::ptree element(dialect);
		element.put("<xmlattr>.xmlns:wsnt", NotificationNamespace);
		response.insert(position, {"wsnt:TopicExpressionDialect", std::move(element)});
	}
	pt::ptree empty_content_dialect;
	empty_content_dialect.put("<xmlattr>.xmlns:tev", EventsNamespace);
	response.insert(position, {"tev:MessageContentFilterDialect", std::move(empty_content_dialect)});
}
} // namespace

std::vector<EventTopicDescription> DeviceIoTopics()
{
	return {{DigitalInputTopic, {{"InputToken", "tt:ReferenceToken"}}, {{"LogicalState", "xsd:boolean"}}, true, {}},
			{RelayTopic, {{"RelayToken", "tt:ReferenceToken"}}, {{"LogicalState", "tt:RelayLogicalState"}}, true, {}}};
}

void ConnectDeviceIoEvents(const std::shared_ptr<device_io::Controller>& controller,
		const std::shared_ptr<EventSource>& source)
{
	const auto state = controller->GetSnapshot();
	const auto portCount = state->inputs.size() + state->relays.size();
	source->AddPropertySnapshot([weak = std::weak_ptr(controller)] {
		std::vector<NotificationMessage> result;
		if (auto io = weak.lock())
		{
			const auto snapshot = io->GetSnapshot();
			const auto utc = utility::datetime::system_utc_datetime();
			for (const auto& input : snapshot->inputs)
				result.push_back(IoMessage(false, input.token, input.active, utc, true));
			for (const auto& relay : snapshot->relays)
				result.push_back(IoMessage(true, relay.token, relay.active, utc, true));
		}
		return result;
	}, {portCount, portCount * 1024});
	controller->Start(source, [weak = std::weak_ptr(source)](const auto& before, const auto& after) {
		if (auto events = weak.lock())
		{
			const auto utc = utility::datetime::system_utc_datetime();
			for (std::size_t index = 0; index < after.relays.size(); ++index)
				if (const auto& relay = after.relays[index]; relay.active != before.relays[index].active)
					events->Post(IoMessage(true, relay.token, relay.active, utc, false));
			for (std::size_t index = 0; index < after.inputs.size(); ++index)
				if (const auto& input = after.inputs[index]; input.active != before.inputs[index].active)
					events->Post(IoMessage(false, input.token, input.active, utc, false));
		}
	});
}

TopicPredicate ParsePullPointTopicFilter(const pt::ptree& request, const Namespaces& topic_namespaces,
		const std::vector<std::string>& topics)
{
	Namespaces scope;
	const auto* envelope = FindElement(request, SoapNamespace, "Envelope", scope);
	const auto* body = envelope ? FindElement(*envelope, SoapNamespace, "Body", scope) : nullptr;
	const auto* operation = body ? FindElement(*body, EventsNamespace, "CreatePullPointSubscription", scope) : nullptr;
	if (!operation)
		throw SubscriptionFault("wsnt:InvalidFilterFault", "Invalid CreatePullPointSubscription element",
				{{EventsNamespace, "CreatePullPointSubscription"}});
	auto filter_scope = scope;
	const auto* filter = FindElement(*operation, EventsNamespace, "Filter", filter_scope);
	for (const auto& [name, node] : *operation)
	{
		auto child_scope = scope;
		AddBindings(node, child_scope);
		auto expanded = ElementName(name, child_scope);
		if (expanded.second == "Filter" && &node != filter)
			throw SubscriptionFault("wsnt:InvalidFilterFault", "Invalid Filter namespace", {expanded});
	}
	if (!filter)
		return {};

	struct Expression
	{
		const pt::ptree& node;
		Namespaces scope;
	};
	std::vector<Expression> expressions;
	std::vector<std::pair<std::string, std::string>> unsupported;
	for (const auto& [name, node] : *filter)
	{
		if (name == "<xmlattr>" || name == "<xmlcomment>")
			continue;
		auto scope = filter_scope;
		AddBindings(node, scope);
		auto expanded = ElementName(name, scope);
		if (expanded == std::pair<std::string, std::string>{NotificationNamespace, "TopicExpression"})
			expressions.push_back({node, std::move(scope)});
		else
			unsupported.push_back(std::move(expanded));
	}
	if (!unsupported.empty())
		throw SubscriptionFault("wsnt:InvalidFilterFault", "Unsupported filter elements", std::move(unsupported));
	if (!boost::trim_copy(filter->data()).empty())
		throw SubscriptionFault("wsnt:InvalidFilterFault", "Filter expressions must be elements", {{EventsNamespace, "Filter"}});
	if (expressions.empty())
		return {};

	std::vector<std::vector<TopicRule>> filters;
	for (const auto& [expression, scope] : expressions)
	{
		const auto dialect = boost::trim_copy(expression.get<std::string>("<xmlattr>.Dialect", ""));
		if (dialect != ConcreteTopicDialect && dialect != ConcreteSetTopicDialect)
			throw SubscriptionFault("wsnt:TopicExpressionDialectUnknownFault", "Unsupported topic expression dialect");

		try
		{
			for (const auto& [name, node] : expression)
				if (name != "<xmlattr>" && name != "<xmlcomment>")
					throw std::invalid_argument("TopicExpression must contain a text expression");
			filters.push_back(ParseTopicExpression(expression.data(), scope, dialect == ConcreteSetTopicDialect));
		}
		catch (const std::invalid_argument& error)
		{
			throw SubscriptionFault("wsnt:InvalidTopicExpressionFault", error.what());
		}
	}

	std::set<std::string> selected;
	for (const auto& topic : topics)
	{
		const auto path = ResolveTopicPath(topic, topic_namespaces);
		if (std::ranges::all_of(filters, [&](const auto& rules) { return MatchesTopic(rules, path); }))
			selected.insert(topic);
	}
	if (selected.empty())
		throw SubscriptionFault("wsnt:TopicNotSupportedFault", "Topic expression selects no supported topic");
	return [selected = std::move(selected)](const std::string& topic) { return selected.contains(topic); };
}

void do_handler_request(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request);

// PullPoint handlers
struct CreatePullPointSubscriptionHandler : public utility::http::RequestHandlerBase
{
	CreatePullPointSubscriptionHandler()
			: utility::http::RequestHandlerBase("CreatePullPointSubscription", osrv::auth::SECURITY_LEVELS::READ_MEDIA)
	{
	}

	OVERLOAD_REQUEST_HANDLER
	{
		auto predicate = ParsePullPointTopicFilter(exns::to_ptree(request->content.string()), XML_NAMESPACES,
				supported_topics);
		auto envelope_tree = utility::soap::getEnvelopeTree(XML_NAMESPACES);

		envelope_tree.add("s:Header.wsa:Action",
											"http://www.onvif.org/ver10/events/wsdl/EventPortType/CreatePullPointSubscriptionResponse");

		const bool use_http_port = EVENT_CONFIGS_TREE.get<bool>("PullPoint.UseHttpServerPort");
		std::string sub_ref = server_configs->PullPointAddress(
			EVENT_CONFIGS_TREE.get<unsigned short>("PullPoint.Port"), use_http_port);

		auto pullpoint = notifications_manager->CreatePullPoint(std::move(predicate));
		sub_ref += pullpoint->GetSubscriptionReference();

		pt::ptree response_node;
		response_node.add("tet:SubscriptionReference.wsa:Address", sub_ref);

		response_node.add("wsnt:CurrentTime", pullpoint->GetLastRenew());
		response_node.add("wsnt:TerminationTime", pullpoint->GetTerminationTime());

		envelope_tree.add_child("s:Body.tet:CreatePullPointSubscriptionResponse", response_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

namespace
{
void WritePullMessagesFault(HttpServer::Response& response, const char* reason, bool over_limit)
{
	auto envelope = utility::soap::getEnvelopeTree(XML_NAMESPACES);
	envelope.put("s:Header.wsa:Action", over_limit
			? "http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/PullMessages/Fault/PullMessagesFaultResponse"
			: "http://www.w3.org/2005/08/addressing/soap/fault");
	envelope.put("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
	envelope.put("s:Body.s:Fault.s:Code.s:Value", "s:Sender");
	envelope.put("s:Body.s:Fault.s:Reason.s:Text", reason);
	envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
	if (over_limit)
	{
		auto& detail = envelope.put_child("s:Body.s:Fault.s:Detail.tet:PullMessagesFaultResponse", {});
		detail.put("tet:MaxTimeout", "PT" + std::to_string(MaxPullMessagesTimeout.count()) + "S");
		detail.put("tet:MaxMessageLimit", EventQueueLimits{}.messages);
	}
	pt::ptree root;
	root.add_child("s:Envelope", envelope);
	std::ostringstream xml;
	pt::write_xml(xml, root);
	response.write(SimpleWeb::StatusCode::client_error_bad_request, xml.str(),
			{{"Content-Type", "application/soap+xml; charset=utf-8"}});
}

std::pair<std::chrono::nanoseconds, int> ParsePullMessagesRequest(const pt::ptree& request)
{
	Namespaces scope;
	auto envelope = FindElement(request, SoapNamespace, "Envelope", scope, false);
	auto body = envelope ? FindElement(*envelope, SoapNamespace, "Body", scope, false) : nullptr;
	auto pull = body ? FindElement(*body, EventsNamespace, "PullMessages", scope, false) : nullptr;
	if (!pull)
		throw std::invalid_argument("Expected PullMessages in the SOAP body");
	auto field = [&](const char* name) {
		auto field_scope = scope;
		auto node = FindElement(*pull, EventsNamespace, name, field_scope, false);
		if (!node || std::any_of(node->begin(), node->end(), [](const auto& child) {
					return child.first != "<xmlattr>";
				}))
			throw std::invalid_argument(std::string("PullMessages requires a simple ") + name);
		return node->data();
	};
	const auto timeout = ParsePullMessagesTimeout(field("Timeout"));
	auto limit = field("MessageLimit");
	boost::trim(limit);
	std::string_view digits(limit);
	if (digits.starts_with('+'))
		digits.remove_prefix(1);
	int messageLimit = 0;
	const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), messageLimit);
	if (error != std::errc{} || end != digits.data() + digits.size() || messageLimit <= 0)
		throw std::invalid_argument("MessageLimit must be a positive xs:int");
	return {timeout, messageLimit};
}
} // namespace

// PullPoint port entrance handler
void HandlePullPointRequest(std::shared_ptr<HttpServer::Response> response,
																 std::shared_ptr<HttpServer::Request> request)
{
	auto request_tree = exns::to_ptree(request->content.string());
	utility::auth::Authenticate(*server_configs, *request, request_tree, osrv::auth::SECURITY_LEVELS::READ_MEDIA);

	auto header_action = exns::find_hierarchy("Envelope.Header.Action", request_tree);
	auto header_message_id = exns::find_hierarchy("Envelope.Header.MessageID", request_tree);
	auto header_to = exns::find_hierarchy("Envelope.Header.To", request_tree);

	log_->Debug("Handling PullPoint/" + header_action + ". Subscription: " + request->path);

	const static std::string ACTION_PULLMESSAGES =
			"http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/PullMessagesRequest";
	const static std::string ACTION_RENEWREQUEST = "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/RenewRequest";
	const static std::string ACTION_SETSYNCHRONIZATIONPOINT =
			"http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/SetSynchronizationPointRequest";
	const static std::string ACTION_UNSUBSCRIBE =
			"http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/UnsubscribeRequest";

	if (header_action == ACTION_PULLMESSAGES)
	{
		try
		{
			const auto [timeout, limit] = ParsePullMessagesRequest(request_tree);
			notifications_manager->PullMessages(response, header_to, header_message_id, timeout, limit);
		}
		catch (const std::invalid_argument& error)
		{
			WritePullMessagesFault(*response, error.what(), false);
		}
		catch (const std::out_of_range& error)
		{
			WritePullMessagesFault(*response, error.what(), true);
		}
	}
	else if (header_action == ACTION_RENEWREQUEST)
	{
		// it's not need now
		// auto termination_time = exns::find_hierarchy("Envelope.Body.PullMessages.TerminationTime", request_tree);
		notifications_manager->Renew(response, header_to, header_message_id);
	}
	else if (header_action == ACTION_SETSYNCHRONIZATIONPOINT)
	{
		notifications_manager->SetSynchronizationPoint(header_to);

		namespace pt = boost::property_tree;
		auto envelope_tree = utility::soap::getEnvelopeTree(XML_NAMESPACES);
		envelope_tree.add("s:Header.wsa:MessageID", header_message_id);
		envelope_tree.add("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
		envelope_tree.add("s:Header.wsa:Action",
											"http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/SetSynchronizationPointResponse");

		envelope_tree.add("s:Body.tet:SetSynchronizationPointResponse", "");

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
	else if (header_action == ACTION_UNSUBSCRIBE)
	{
		notifications_manager->Unsubscribe(header_to);

		namespace pt = boost::property_tree;
		auto envelope_tree = utility::soap::getEnvelopeTree(XML_NAMESPACES);
		envelope_tree.add("s:Header.wsa:MessageID", header_message_id);
		envelope_tree.add("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
		envelope_tree.add("s:Header.wsa:Action",
											"http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/UnsubscribeResponse");

		envelope_tree.add("s:Body.wsnt:UnsubscribeResponse", "");

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
	else
	{
		// TODO: send something
		// *response << "HTTP/1.1 400 Bad request\r\n" << "Content-Length: 0\r\n" << "Connection: close\r\n" << "\r\n";
	}
}

void PullPointPortDefaultHandler(std::shared_ptr<HttpServer::Response> response,
		std::shared_ptr<HttpServer::Request> request)
{
	try
	{
		HandlePullPointRequest(response, request);
	}
	catch (const utility::auth::Rejected& e)
	{
		utility::auth::Reject(*response, *server_configs, e);
	}
	catch (const SubscriptionFault& fault)
	{
		response->write(SimpleWeb::StatusCode::server_error_internal_server_error, serialize_subscription_fault(fault),
				{{"Content-Type", "application/soap+xml; charset=utf-8"}});
	}
	catch (const std::exception& error)
	{
		log_->Warn(std::string("Invalid PullPoint request: ") + error.what());
		auto envelope = utility::soap::getEnvelopeTree(XML_NAMESPACES);
		envelope.put("s:Body.s:Fault.s:Code.s:Value", "s:Sender");
		envelope.put("s:Body.s:Fault.s:Reason.s:Text", "Invalid PullPoint request");
		envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		response->write(SimpleWeb::StatusCode::server_error_internal_server_error, xml.str(),
				{{"Content-Type", "application/soap+xml; charset=utf-8"}});
	}
}

// EVENTS SERVICE PORT
struct GetEventPropertiesHandler : public utility::http::RequestHandlerBase
{
	GetEventPropertiesHandler()
			: utility::http::RequestHandlerBase("GetEventProperties", osrv::auth::SECURITY_LEVELS::READ_MEDIA)
	{
	}

	OVERLOAD_REQUEST_HANDLER
	{
		auto configs_node = EVENT_CONFIGS_TREE.get_child(GetEventProperties);

		std::string response_body;
		auto isStaticResponse = configs_node.get<bool>("ReadResponseFromFile");
		if (isStaticResponse)
		{
			auto response_filename = configs_node.get<std::string>("ResponseFilePath");
			std::ifstream event_file(CONFIGS_PATH + response_filename);
			if (!event_file.is_open())
				throw std::runtime_error("Couldn't read specified response file: " + response_filename);

			pt::ptree document;
			pt::read_xml(event_file, document, pt::xml_parser::no_concat_text);
			Namespaces scope;
			auto* envelope = FindElement(document, SoapNamespace, "Envelope", scope);
			auto* body = envelope ? FindElement(*envelope, SoapNamespace, "Body", scope) : nullptr;
			auto* properties = body ? FindElement(*body, EventsNamespace, "GetEventPropertiesResponse", scope) : nullptr;
			if (!properties)
				throw std::runtime_error("Invalid GetEventProperties response file: " + response_filename);
			auto topicScope = scope;
			auto* topics = FindElement(*properties, "http://docs.oasis-open.org/wsn/t-1", "TopicSet", topicScope);
			if (!topics)
				throw std::runtime_error("Missing TopicSet in GetEventProperties response file");
			if (server_configs->device_io)
				MergeIoTopics(*topics, topicScope);
			if (server_configs->ptz_controller)
			{
				for (const auto* prefix : {"tns1", "tt", "xsd", "wstop", "osrv"})
					topics->put(std::string("<xmlattr>.xmlns:") + prefix, XML_NAMESPACES.at(prefix));
				for (const auto& description : PtzEventTopics())
				{
					EventPropertiesSerializer serializer(description.topic, description.source_properties,
							description.data_properties, description.is_property, description.data_elements);
					topics->put_child(serializer.Path() + "." + serializer.Name(),
							serializer.Ptree().get_child(serializer.Name()));
				}
			}
			SetFilterDialects(*properties, scope);
			std::ostringstream xml;
			pt::write_xml(xml, document);
			response_body = xml.str();
		}
		else
		{
			auto request_tree = exns::to_ptree(request->content.string());

			namespace pt = boost::property_tree;
			auto envelope_tree = utility::soap::getEnvelopeTree(XML_NAMESPACES);
			envelope_tree.add("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
			envelope_tree.add("s:Header.wsa:Action",
												"http://www.onvif.org/ver10/events/wsdl/EventPortType/GetEventPropertiesResponse");

			pt::ptree response_tree;
			response_tree.add("tet:TopicNamespaceLocation", "http://www.onvif.org/onvif/ver10/topics/topicns.xml");
			response_tree.add("wsnt:FixedTopicSet", "true");

			if (server_configs->device_io)
				MergeIoTopics(response_tree.put_child("wstop:TopicSet", {}), XML_NAMESPACES);

			for (const auto& description : additional_event_topics)
			{
				EventPropertiesSerializer serializer(
						description.topic, description.source_properties, description.data_properties,
						description.is_property, description.data_elements);
				response_tree.put_child("wstop:TopicSet." + serializer.Path() + "." + serializer.Name(),
						serializer.Ptree().get_child(serializer.Name()));
			}

			{ // Motion alarm
				StringPairsList_t source_props = {{"Source", "tt:ReferenceToken"}};
				StringPairsList_t data_props = {{"State", "xsd:boolean"}};
				EventPropertiesSerializer serializer(EVENT_CONFIGS_TREE.get<std::string>("MotionAlarm.Topic"), source_props,
																						 data_props);

				response_tree.put_child("wstop:TopicSet." + serializer.Path() + "." + serializer.Name(),
						serializer.Ptree().get_child(serializer.Name()));
			}

			{
				// Cell motion
				StringPairsList_t source_props = {{"VideoSourceConfigurationToken", "tt:ReferenceToken"},
																				 {"VideoAnalyticsConfigurationToken", "tt:ReferenceToken"},
																				 {"Rule", "xsd:string"}};

				StringPairsList_t data_props;
				data_props.push_back(
						std::make_pair(EVENT_CONFIGS_TREE.get<std::string>("CellMotion.DataItemName"), "xsd:boolean"));

				EventPropertiesSerializer serializer(EVENT_CONFIGS_TREE.get<std::string>("CellMotion.Topic"), source_props,
																						 data_props);

				response_tree.put_child("wstop:TopicSet." + serializer.Path() + "." + serializer.Name(),
																serializer.Ptree().get_child(serializer.Name()));
			}

			{
				// Audio detection
				StringPairsList_t source_props = {{"AudioSourceConfigurationToken", "tt:ReferenceToken"},
																				 {"AudioAnalyticsConfigurationToken", "tt:ReferenceToken"},
																				 {"Rule", "xsd:string"}};

				StringPairsList_t data_props;
				data_props.push_back(
						std::make_pair(EVENT_CONFIGS_TREE.get<std::string>("AudioDetection.DataItemName"), "xsd:boolean"));

				EventPropertiesSerializer serializer(EVENT_CONFIGS_TREE.get<std::string>("AudioDetection.Topic"), source_props,
																						 data_props);

				response_tree.put_child("wstop:TopicSet." + serializer.Path() + "." + serializer.Name(),
						serializer.Ptree().get_child(serializer.Name()));
			}

			response_tree.add("tet:MessageContentSchemaLocation", "http://www.onvif.org/onvif/ver10/schema/onvif.xsd");
			SetFilterDialects(response_tree, XML_NAMESPACES);

			envelope_tree.add_child("s:Body.tet:GetEventPropertiesResponse", response_tree);

			pt::ptree root_tree;
			root_tree.put_child("s:Envelope", envelope_tree);

			std::ostringstream os;
			pt::write_xml(os, root_tree);
			response_body = os.str();
		}

		utility::http::fillResponseWithHeaders(*response, response_body);
	}
};

// DEFAULT HANDLER
void EventServiceHandler(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request)
{
	if (auto delay = server_configs->network_delay_simulation_; delay > 0)
	{
		auto timer = std::make_shared<boost::asio::deadline_timer>(*server_configs->io_context_,
																															 boost::posix_time::milliseconds(delay));
		timer->async_wait([timer, response, request](const boost::system::error_code& ec) {
			if (ec)
				return;

			do_handler_request(response, request);
		});
	}
	else
	{
		do_handler_request(response, request);
	}
}

void do_handler_request(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request)
{
	// extract requested method
	std::string method;
	auto content = request->content.string();
	std::istringstream is(content);
	exns::Parser tree;
	try
	{
		pt::xml_parser::read_xml(is, static_cast<pt::ptree&>(tree));
		method = tree.___getMethod();
	}
	catch (const pt::xml_parser_error& e)
	{
		log_->Error(e.what());
	}

	auto handler_it = std::find_if(handlers.begin(), handlers.end(), [&method](const utility::http::HandlerSP handler) {
		return handler->get_name() == method;
	});

	// handle requests
	if (handler_it != handlers.end())
	{
		// checking user credentials
		try
		{
			auto handler_ptr = *handler_it;
			log_->Debug("Handling EventService request: " + handler_ptr->get_name());

			auto current_user =
					utility::auth::Authenticate(*server_configs, *request, tree, handler_ptr->get_security_level());

			server_configs->journal->Client("ONVIF", request->remote_endpoint().address().to_string(),
					current_user == osrv::auth::USER_TYPE::ADMIN ? "administrator" :
				current_user == osrv::auth::USER_TYPE::OPERATOR ? "operator" :
				current_user == osrv::auth::USER_TYPE::USER ? "user" : "unauthenticated");
			(*handler_ptr)(response, request);
		}
		catch (const utility::auth::Rejected& e)
		{
			server_configs->journal->Add("warn", "client", "ONVIF",
					"Authentication or access check rejected a request from " +
					request->remote_endpoint().address().to_string());
			log_->Error(e.what());

			utility::auth::Reject(*response, *server_configs, e);
		}
		catch (const SubscriptionFault& fault)
		{
			response->write(SimpleWeb::StatusCode::server_error_internal_server_error, serialize_subscription_fault(fault, true),
					{{"Content-Type", "application/soap+xml; charset=utf-8"}});
		}
		catch (const std::exception& e)
		{
			log_->Error("A server's error occured in DeviceService while processing: " + method + ". Info: " + e.what());
			server_configs->journal->Add("error", "system", "ONVIF events", "Event service request failed; see process log");

			*response << "HTTP/1.1 500 Server error\r\nContent-Length: " << 0 << "\r\n\r\n";
		}
	}
	else
	{
		log_->Error("Not found an appropriate handler in DeviceService for: " + method);
		*response << "HTTP/1.1 400 Bad request\r\nContent-Length: " << 0 << "\r\n\r\n";
	}
};

void init_service(HttpServer& srv, const osrv::ServerConfigs& server_configs_instance, const std::string& configs_path,
									ILogger& logger, const std::shared_ptr<EventSource>& source,
									const std::vector<EventGeneratorRegistration>& generators,
									const utility::media::ChannelTopology& topology)
{
	if (log_ != nullptr)
		return log_->Error("EventService is already inited!");

	log_ = &logger;
	log_->Info("Initiating Event service...");

	std::unique_ptr<osrv::HttpServer> events_http_server;

	http_server_intance = &srv;

	server_configs = &server_configs_instance;
	digest_session = server_configs_instance.digest_session_;

	CONFIGS_PATH = configs_path;

	// getting service's configs
	pt::read_json(configs_path + EVENT_CONFIGS_FILE, EVENT_CONFIGS_TREE);

	auto namespaces_tree = EVENT_CONFIGS_TREE.get_child("Namespaces");
	for (const auto& n : namespaces_tree)
		XML_NAMESPACES.insert({n.first, n.second.get_value<std::string>()});
	XML_NAMESPACES["osrv"] = PtzTopicNamespace;
	source->SetNamespaces(XML_NAMESPACES);

	notifications_manager =
			std::make_unique<osrv::event::NotificationsManager>(logger, XML_NAMESPACES, source);

	for (const auto* id : {"MotionAlarm", "CellMotion", "AudioDetection"})
		server_configs->detectors->Register(id, EVENT_CONFIGS_TREE.get<std::string>(std::string(id) + ".Topic"), true);
	if (server_configs->device_io)
	{
		for (const auto& topic : DeviceIoTopics())
			supported_topics.push_back(topic.topic);
		ConnectDeviceIoEvents(server_configs->device_io, source);
	}

	const pt::ptree empty;
	std::vector<std::string> videoSources;
	auto& io = notifications_manager->GetIoContext();
	for (const auto& [key, channel] : topology.Channels())
	{
		const auto video = channel.get<std::string>("videoSource.token");
		const auto& media = channel.get_child("media");
		videoSources.push_back(video);
		auto attach = [&](std::shared_ptr<IEventGenerator> generator) {
			generator->SetVideoSource(video);
			supported_topics.push_back(generator->Topic());
			notifications_manager->AddGenerator(std::move(generator));
		};
		attach(std::make_shared<MotionAlarmEventGenerator>(video,
				EVENT_CONFIGS_TREE.get<int>("MotionAlarm.EventGenerationTimeout", 30),
				EVENT_CONFIGS_TREE.get<std::string>("MotionAlarm.Topic"), io, *log_));
		for (const auto& [name, sourceConfig] : media.get_child("VideoSource"))
			for (const auto& [entry, analytics] : sourceConfig.get_child("CompatibleAnalyticsConfigurations", empty))
				attach(std::make_shared<CellMotionEventGenerator>(sourceConfig.get<std::string>("token"), analytics.data(),
						EVENT_CONFIGS_TREE.get<std::string>("CellMotion.Rule"),
						EVENT_CONFIGS_TREE.get<std::string>("CellMotion.DataItemName"),
						EVENT_CONFIGS_TREE.get<int>("CellMotion.EventGenerationTimeout", 30),
						EVENT_CONFIGS_TREE.get<std::string>("CellMotion.Topic"), io, *log_));
		for (const auto& [name, audio] : media.get_child("AudioSource"))
			attach(std::make_shared<AudioDetectectionEventGenerator>(audio.get<std::string>("token"),
					EVENT_CONFIGS_TREE.get<std::string>("AudioDetection.AnalyticsConfigurationToken"),
					EVENT_CONFIGS_TREE.get<std::string>("AudioDetection.Rule"),
					EVENT_CONFIGS_TREE.get<std::string>("AudioDetection.DataItemName"),
					EVENT_CONFIGS_TREE.get<int>("AudioDetection.EventGenerationTimeout", 30),
					EVENT_CONFIGS_TREE.get<std::string>("AudioDetection.Topic"), io, *log_));
		if (!media.get_child("Analytics", empty).empty())
			for (const auto& registration : generators)
			{
				auto generator = registration.create(EVENT_CONFIGS_TREE, io, *log_);
				if (!generator)
					throw std::invalid_argument("Event generator factory returned null for topic: " + registration.description.topic);
				attach(std::move(generator));
			}
	}
	for (const auto& registration : generators)
		additional_event_topics.push_back(registration.description);
	// Recording history notifications are provided by the Recording Search service.
	const auto dynamic_topic_begin = additional_event_topics.size();
	additional_event_topics.push_back({"tns1:RecordingHistory/Recording/State",
		{{"RecordingToken", "tt:ReferenceToken"}}, {{"IsRecording", "xsd:boolean"}}, true, {}});
	additional_event_topics.push_back({"tns1:RecordingHistory/Track/State",
		{{"RecordingToken", "tt:ReferenceToken"}, {"Track", "tt:ReferenceToken"}},
		{{"IsDataPresent", "xsd:boolean"}}, true, {}});
	if (server_configs->archive)
	{
		const auto topics = RecordingEventTopics(server_configs->receiver_enabled);
		additional_event_topics.insert(additional_event_topics.end(), topics.begin(), topics.end());
		ConnectRecordingEvents(server_configs->archive, source, server_configs->receiver_enabled);
	}

	if (server_configs->ptz_controller)
	{
		const auto topics = PtzEventTopics();
		additional_event_topics.insert(additional_event_topics.end(), topics.begin(), topics.end());
		ConnectPtzEvents(server_configs->ptz_controller, source);
	}

	for (auto index = dynamic_topic_begin; index < additional_event_topics.size(); ++index)
		supported_topics.push_back(additional_event_topics[index].topic);
	std::ranges::sort(supported_topics);
	supported_topics.erase(std::unique(supported_topics.begin(), supported_topics.end()), supported_topics.end());

	for (const auto* id : {"MotionAlarm", "CellMotion", "AudioDetection",
		"tt:MotionRegionDetector", "tt:LineDetector", "tt:LineCounting", "tt:FieldDetector",
		"tt:LicensePlateRecognition", "tt:FaceRecognition"})
	{
		const auto section = DetectorControls::Section(id);
		if (!source->HasDetector(id)) continue;
		source->ConfigureDetector(id, EVENT_CONFIGS_TREE.get<int>(section + ".EventGenerationTimeout", 30),
			EVENT_CONFIGS_TREE.get<bool>(section + ".AutoGenerateEvents", true),
			EVENT_CONFIGS_TREE.get<bool>(section + ".Enabled", true));
		for (const auto& video : videoSources)
		{
			const auto path = "ChannelDetectors." + video + "." + section;
			const auto local = EVENT_CONFIGS_TREE.get_child_optional(path);
			if (!local || !source->HasDetector(id, video))
				continue;
			source->ConfigureDetector(id,
					local->get<int>("EventGenerationTimeout", EVENT_CONFIGS_TREE.get<int>(section + ".EventGenerationTimeout", 30)),
					local->get<bool>("AutoGenerateEvents", EVENT_CONFIGS_TREE.get<bool>(section + ".AutoGenerateEvents", true)),
					local->get<bool>("Enabled", EVENT_CONFIGS_TREE.get<bool>(section + ".Enabled", true)), video);
		}
	}

	notifications_manager->Run();

	// event service handlers
	handlers.emplace_back(new GetEventPropertiesHandler{});

	// PullPoint handlers
	handlers.emplace_back(new CreatePullPointSubscriptionHandler{});

	srv.resource["/onvif/event_service"]["POST"] = EventServiceHandler;

	// use this pattern to register a default handler for the Pullpoint requests
	// NOTE: this path pattern should be match the one generated
	// in the NotificationsManager for a new subscription
	const std::string SUBSCRIPTIONS_REFERENCES = "/onvif/event_service/s([0-9]+)";

	bool useOwnPort = !EVENT_CONFIGS_TREE.get<bool>("PullPoint.UseHttpServerPort");
	if (useOwnPort)
	{
		auto ownPort = EVENT_CONFIGS_TREE.get<unsigned short>("PullPoint.Port");
		events_http_server.reset(new osrv::HttpServer());
		events_http_server->config.address = server_configs_instance.ipv4_address_;
		events_http_server->config.port = ownPort;
		if (server_configs_instance.AdvertiseHttps())
			events_http_server->tls_context = utility::MakeTlsContext(server_configs_instance.tls_certificate_,
					server_configs_instance.tls_private_key_, server_configs_instance.advertised_ipv4_);
		events_http_server->resource[SUBSCRIPTIONS_REFERENCES]["POST"] = PullPointPortDefaultHandler;

		// TODO: join this
		std::thread t([server = std::move(events_http_server), l = log_]() {
			try
			{
				server->start();
			}
			catch (const std::exception& e)
			{
				l->Error(std::string("Events http server finished with error: ") + e.what());
			}
		});

		t.detach();
	}
	else
	{

		srv.resource[SUBSCRIPTIONS_REFERENCES]["POST"] = PullPointPortDefaultHandler;
	}

} // init service

void stop_service()
{
	notifications_manager.reset();
}

} // namespace event
} // namespace osrv
