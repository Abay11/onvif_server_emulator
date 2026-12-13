#include "../utility/ChannelTopology.h"
#include "../utility/RequestAuthentication.h"
#include "event_service.h"
#include "BasicNotification.h"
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
#include "../utility/ConfigValidation.h"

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

static const osrv::ServerConfigs* server_configs = nullptr;
static std::unique_ptr<osrv::event::NotificationsManager> notifications_manager;
static std::unique_ptr<osrv::event::BasicNotification> basic_notification;
namespace
{
struct SubscriptionListener
{
	std::unique_ptr<osrv::HttpServer> server;
	std::jthread worker;

	void Stop()
	{
		if (!server)
			return;
		server->stop();
		if (server->io_service)
			server->io_service->stop();
		if (worker.joinable())
			worker.join();
	}

	~SubscriptionListener() { Stop(); }
};

SubscriptionListener subscription_listener;
} // namespace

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
std::chrono::nanoseconds ParseFixedDuration(std::string_view duration, std::chrono::seconds maximum)
{
	constexpr auto whitespace = " \t\r\n";
	const auto first = duration.find_first_not_of(whitespace);
	const std::invalid_argument invalid("Expected a non-negative fixed XML Schema duration");
	if (first == std::string_view::npos || duration[first] != 'P')
		throw invalid;
	duration = duration.substr(first + 1, duration.find_last_not_of(whitespace) - first);
	if (duration.empty())
		throw invalid;

	const auto maxSeconds = static_cast<std::uint64_t>(maximum.count());
	constexpr std::array<unsigned, 6> secondsPerUnit{0, 0, 86400, 3600, 60, 1};
	std::uint64_t seconds = 0;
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
		std::uint64_t count = 0;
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
		throw std::out_of_range("Duration exceeds the supported maximum");
	return std::chrono::seconds(seconds) + std::chrono::nanoseconds(nanoseconds);
}

std::chrono::nanoseconds ParsePullMessagesTimeout(std::string_view duration)
{
	return ParseFixedDuration(duration, MaxPullMessagesTimeout);
}

static std::vector<utility::http::HandlerSP> handlers;
static std::vector<EventTopicDescription> additional_event_topics;

static std::vector<std::string> supported_topics;

namespace
{
constexpr char SoapNamespace[] = "http://www.w3.org/2003/05/soap-envelope";
constexpr char EventsNamespace[] = "http://www.onvif.org/ver10/events/wsdl";
constexpr char AddressingNamespace[] = "http://www.w3.org/2005/08/addressing";
constexpr char EventActions[] = "http://www.onvif.org/ver10/events/wsdl/EventPortType/";
constexpr char PullActions[] = "http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/";
constexpr char ManagerActions[] = "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/";
constexpr char ProducerActions[] = "http://docs.oasis-open.org/wsn/bw-2/NotificationProducer/";
constexpr char TopicsNamespace[] = "http://docs.oasis-open.org/wsn/t-1";
constexpr char StandardTopicsNamespace[] = "http://www.onvif.org/ver10/topics";
constexpr char CustomNamespaceRoute[] = "onvif/event_service/custom-topics.xml";
constexpr char NotificationNamespace[] = "http://docs.oasis-open.org/wsn/b-2";
using Namespaces = std::map<std::string, std::string>;
const pt::ptree Empty;
pt::ptree base_properties;
Namespaces topic_aliases;
std::string custom_prefix = CustomTopicPrefix;
std::map<TopicPath, bool> base_branches;
std::set<TopicPath> base_custom_topics;
std::map<std::string, TopicPath> base_custom_roots;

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
struct EventRequest
{
	const pt::ptree* envelope;
	const pt::ptree* body;
	const pt::ptree* operation;
	Namespaces scope;
	std::string uri;
	std::string name;
	std::optional<std::string> action;
	std::string message_id;
	std::string to;
};

EventRequest ReadEventRequest(const pt::ptree& document)
{
	Namespaces envelopeScope;
	const auto* envelope = FindElement(document, SoapNamespace, "Envelope", envelopeScope, false);
	auto scope = envelopeScope;
	const auto* body = envelope ? FindElement(*envelope, SoapNamespace, "Body", scope, false) : nullptr;
	if (!body || utility::soap::HasText(*body))
		throw std::invalid_argument("Expected a SOAP 1.2 Body");
	auto elements = utility::soap::Elements(*body);
	if (elements.empty() || std::next(elements.begin()) != elements.end())
		throw std::invalid_argument("Expected one Event operation");
	const auto& [tag, operation] = *elements.begin();
	AddBindings(operation, scope);
	auto [uri, name] = ElementName(tag, scope);
	auto headerScope = envelopeScope;
	const auto* header = FindElement(*envelope, SoapNamespace, "Header", headerScope, false);
	auto address = [&](const char* field) {
		auto fieldScope = headerScope;
		const auto* node = header ? FindElement(*header, AddressingNamespace, field, fieldScope, false) : nullptr;
		if (node && !utility::soap::Elements(*node).empty())
			throw std::invalid_argument(std::string("Invalid WS-Addressing ") + field);
		return node ? std::optional(node->data()) : std::nullopt;
	};
	return {envelope, body, &operation, std::move(scope), std::move(uri), std::move(name),
			address("Action"), address("MessageID").value_or(""), address("To").value_or("")};
}

std::optional<std::string> TerminationTime(const EventRequest& event, bool renew = false)
{
	auto scope = event.scope;
	const auto* name = renew ? "TerminationTime" : "InitialTerminationTime";
	const auto* element = FindElement(*event.operation, event.uri.c_str(), name, scope, false);
	for (const auto& [tag, child] : utility::soap::Elements(*event.operation))
		if (&child != element && exns::get_element_without_ns(tag) == name)
			throw std::invalid_argument(std::string("Incorrect namespace for ") + name);
	if (!element)
	{
		if (renew)
			throw std::invalid_argument("Renew requires a TerminationTime element");
		return std::nullopt;
	}
	if (!utility::soap::Elements(*element).empty())
		return std::string{};
	const auto attributes = element->get_child_optional("<xmlattr>");
	if (attributes)
		for (const auto& [name, value] : *attributes)
		{
			const auto colon = name.find(':');
			if (colon == std::string::npos)
				continue;
			const auto [uri, local] = ElementName(name, scope);
			if (uri == "http://www.w3.org/2001/XMLSchema-instance" && local == "nil" &&
					(value.data() == "true" || value.data() == "1"))
				return !utility::soap::HasText(*element) ? std::nullopt : std::optional<std::string>("");
		}
	return element->data();
}

void CheckEventAction(const EventRequest& event, const HttpServer::Request& request, const char* prefix)
{
	const auto expected = prefix + event.name + "Request";
	const auto contentType = request.header.find("Content-Type");
	if ((event.action && boost::trim_copy(*event.action) != expected) ||
			!utility::soap::CheckAction({event.envelope, event.body, event.operation},
					contentType == request.header.end() ? "" : contentType->second, expected))
		throw std::invalid_argument("Action does not match the SOAP body");
}

void WriteEventResponse(HttpServer::Response& response, const std::string& action, const std::string& messageId,
		const std::string& element, const pt::ptree& content)
{
	auto envelope = utility::soap::getEnvelopeTree(XML_NAMESPACES);
	envelope.put("s:Header.wsa:Action", action);
	envelope.put("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
	if (!messageId.empty())
		envelope.put("s:Header.wsa:RelatesTo", messageId);
	envelope.add_child("s:Body." + element, content);
	pt::ptree document;
	document.add_child("s:Envelope", envelope);
	utility::http::fillResponseWithHeaders(response, write_notification_xml(document));
}

void WriteEventFault(HttpServer::Response& response, const SubscriptionFault& fault,
		SimpleWeb::StatusCode status = SimpleWeb::StatusCode::server_error_internal_server_error)
{
	response.write(status, serialize_subscription_fault(fault), {{"Content-Type", "application/soap+xml; charset=utf-8"}});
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

// Paths carry the effective topic namespace at every step. Only a root or a
// namespace transition is represented by a qualified element in a TopicSet.
std::string CanonicalTopic(const TopicPath& path)
{
	std::string result, previous;
	for (const auto& [uri, name] : path)
	{
		if (!result.empty())
			result += '/';
		if (uri != previous)
			result += std::string(uri == CustomTopicNamespace ? custom_prefix : "tns1") + ':';
		result += name;
		previous = uri;
	}
	return result;
}

void CollectBranches(const pt::ptree& parent, const Namespaces& scope, const TopicPath& path = {})
{
	for (const auto& [name, node] : parent)
	{
		if (name.starts_with('<'))
			continue;
		auto bindings = scope;
		AddBindings(node, bindings);
		const auto [uri, local] = ElementName(name, bindings);
		const auto previous = path.empty() ? std::string{} : path.back().first;
		const auto& topicNamespace = uri.empty() ? previous : uri;
		if (!IsNCName(local) || (topicNamespace != StandardTopicsNamespace && topicNamespace != CustomTopicNamespace) ||
				(previous == CustomTopicNamespace && topicNamespace != previous))
			continue;
		TopicPath child = path;
		child.emplace_back(topicNamespace, local);
		auto flag = node.get<std::string>("<xmlattr>.final", "");
		bool advertised = false;
		for (const auto& [attribute, value] : node.get_child("<xmlattr>", Empty))
		{
			if (attribute.find(':') == std::string::npos)
				continue;
			const auto [attributeUri, attributeName] = ElementName(attribute, bindings);
			if (attributeUri == TopicsNamespace && attributeName == "final")
				flag = value.data();
			if (attributeUri == TopicsNamespace && attributeName == "topic")
				advertised = value.data() == "true" || value.data() == "1";
		}
		base_branches[child] = (flag == "true" || flag == "1");
		if (topicNamespace == CustomTopicNamespace)
		{
			if (topicNamespace != previous)
				base_custom_roots.try_emplace(local, path);
			auto descriptionScope = bindings;
			if (advertised || FindElement(node, "http://www.onvif.org/ver10/schema", "MessageDescription",
					descriptionScope, false))
				base_custom_topics.insert(child);
		}
		for (const auto& [prefix, binding] : bindings)
			if (!prefix.empty() && (binding == StandardTopicsNamespace || binding == CustomTopicNamespace))
				topic_aliases.try_emplace(prefix, binding);
		CollectBranches(node, bindings, child);
	}
}

pt::ptree& EventProperties(pt::ptree& document, Namespaces& scope)
{
	auto* envelope = FindElement(document, SoapNamespace, "Envelope", scope, false);
	auto* body = envelope ? FindElement(*envelope, SoapNamespace, "Body", scope, false) : nullptr;
	auto* properties = body ? FindElement(*body, EventsNamespace, "GetEventPropertiesResponse", scope, false) : nullptr;
	if (!properties)
		throw std::invalid_argument("Invalid GetEventProperties response document");
	return *properties;
}

pt::ptree& TopicSet(pt::ptree& properties, Namespaces& scope)
{
	auto* topics = FindElement(properties, TopicsNamespace, "TopicSet", scope, false);
	if (!topics)
		throw std::invalid_argument("Missing TopicSet in GetEventProperties response");
	return *topics;
}

pt::ptree& AddTopicNode(pt::ptree& topicSet, Namespaces scope, const TopicPath& path)
{
	auto* parent = &topicSet;
	std::string previous;
	for (const auto& [uri, local] : path)
	{
		const bool qualified = uri != previous;
		pt::ptree* child = nullptr;
		for (auto& [tag, node] : *parent)
		{
			if (tag.starts_with('<'))
				continue;
			auto bindings = scope;
			AddBindings(node, bindings);
			const auto [xmlUri, xmlLocal] = ElementName(tag, bindings);
			if (xmlLocal == local && (qualified ? xmlUri == uri :
					xmlUri.empty() || (xmlUri == uri && uri == StandardTopicsNamespace)))
			{
				child = &node;
				break;
			}
		}
		if (!child)
		{
			const std::string prefix = uri == CustomTopicNamespace ? custom_prefix : "tns1";
			pt::ptree node;
			if (qualified)
				node.put("<xmlattr>.xmlns:" + prefix, uri);
			else if (scope.contains("") && !scope.at("").empty())
				node.put("<xmlattr>.xmlns", "");
			child = &parent->push_back({qualified ? prefix + ':' + local : local, std::move(node)})->second;
		}
		AddBindings(*child, scope);
		parent = child;
		previous = uri;
	}
	return *parent;
}

void MergeCustomTopics(pt::ptree& document, const CustomDetectorCatalog& catalog)
{
	Namespaces scope;
	auto& properties = EventProperties(document, scope);
	auto fixedScope = scope;
	auto* fixed = FindElement(properties, NotificationNamespace, "FixedTopicSet", fixedScope, false);
	if (!fixed)
		throw std::invalid_argument("Missing FixedTopicSet in GetEventProperties response");
	fixed->erase("<xmltext>");
	fixed->put_value("false");
	auto beforeFixed = std::ranges::find_if(properties, [&](auto& item) { return &item.second == fixed; });
	pt::ptree location;
	location.put("<xmlattr>.xmlns:tet", EventsNamespace);
	location.put_value(server_configs->HttpAddress() + CustomNamespaceRoute);
	properties.insert(beforeFixed, {"tet:TopicNamespaceLocation", std::move(location)});

	auto& topics = TopicSet(properties, scope);
	for (const auto& detector : catalog)
	{
		auto& node = AddTopicNode(topics, scope, detector.path);
		node.put("<xmlattr>.xmlns:wstop", TopicsNamespace);
		node.put("<xmlattr>.wstop:topic", "true");
		pt::ptree description;
		description.put("<xmlattr>.xmlns:tt", "http://www.onvif.org/ver10/schema");
		description.put("<xmlattr>.xmlns:xs", "http://www.w3.org/2001/XMLSchema");
		description.put(std::string("<xmlattr>.xmlns:") + custom_prefix, CustomTopicNamespace);
		description.put("<xmlattr>.IsProperty", "false");
		auto addField = [&](const char* list, const auto& field) {
			pt::ptree item;
			item.put("<xmlattr>.Name", field.name);
			item.put("<xmlattr>.Type", field.XsdType());
			description.add_child(list, item);
		};
		for (const auto& field : detector.source)
			addField("tt:Source.tt:SimpleItemDescription", field);
		for (const auto& field : detector.data)
			addField("tt:Data.tt:SimpleItemDescription", field);
		node.add_child("tt:MessageDescription", std::move(description));
	}
}

pt::ptree CustomNamespaceDefinition(const CustomDetectorCatalog& catalog)
{
	pt::ptree definition;
	definition.put("<xmlattr>.xmlns:wstop", TopicsNamespace);
	definition.put("<xmlattr>.xmlns:tns1", StandardTopicsNamespace);
	definition.put("<xmlattr>.name", "EmulatorCustomEvents");
	definition.put("<xmlattr>.targetNamespace", CustomTopicNamespace);
	for (const auto& detector : catalog)
	{
		pt::ptree* parent = &definition;
		TopicPath preceding;
		for (const auto& [uri, name] : detector.path)
		{
			if (uri == CustomTopicNamespace)
			{
				auto topic = std::ranges::find_if(*parent, [&](const auto& item) {
					return item.first == "wstop:Topic" && item.second.template get<std::string>("<xmlattr>.name") == name;
				});
				if (topic == parent->end())
				{
					pt::ptree child;
					child.put("<xmlattr>.name", name);
					if (parent == &definition && !preceding.empty())
						child.put("<xmlattr>.parent", CanonicalTopic(preceding));
					topic = parent->push_back({"wstop:Topic", std::move(child)});
				}
				parent = &topic->second;
			}
			preceding.emplace_back(uri, name);
		}
	}
	pt::ptree document;
	document.push_back({"wstop:TopicNamespace", std::move(definition)});
	return document;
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
	pt::ptree content_dialect(ItemFilterDialect);
	content_dialect.put("<xmlattr>.xmlns:tev", EventsNamespace);
	response.insert(position, {"tev:MessageContentFilterDialect", std::move(content_dialect)});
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

CustomDetectorCatalog PrepareCustomDetectors(const pt::ptree& config)
{
	CustomDetectorCatalog catalog;
	std::set<std::string> ids;
	auto topics = base_custom_topics;
	auto roots = base_custom_roots;
	for (const auto& [_, definition] : config.get_child("CustomDetectors", Empty))
	{
		const auto path = "/CustomDetectors/" + std::to_string(catalog.size());
		auto detector = ReadCustomDetector(definition, path, custom_prefix);
		if (!ids.insert(detector.id).second)
			CustomDetectorError(path + "/Id", "Detector IDs must be unique");
		const auto name = definition.get<std::string>("EventName");
		if (!IsNCName(name))
			CustomDetectorError(path + "/EventName", "Enter an XML local name");
		const auto parent = definition.get<std::string>("ParentTopic");
		try
		{
			detector.path = ResolveTopicPath(parent, topic_aliases);
		}
		catch (const std::invalid_argument& error)
		{
			CustomDetectorError(path + "/ParentTopic", error.what());
		}
		TopicPath foreign;
		std::size_t start = 0;
		std::istringstream segments(parent);
		for (std::string segment, previous; std::getline(segments, segment, '/'); ++start)
		{
			const auto& [uri, local] = detector.path[start];
			if (segment.find(':') != std::string::npos && uri == previous)
				CustomDetectorError(path + "/ParentTopic", "Only namespace roots can have a prefix");
			if (uri != CustomTopicNamespace)
			{
				if (uri != StandardTopicsNamespace || previous == CustomTopicNamespace)
					CustomDetectorError(path + "/ParentTopic", "Unknown or unsupported parent namespace");
				foreign.emplace_back(uri, local);
			}
			previous = uri;
		}
		if (!foreign.empty())
		{
			const auto branch = base_branches.find(foreign);
			if (branch == base_branches.end() || branch->second)
				CustomDetectorError(path + "/ParentTopic", "Select an existing topic branch that permits extensions");
		}
		TopicPath ancestor;
		for (const auto& segment : detector.path)
		{
			const auto branch = base_branches.find(ancestor);
			ancestor.push_back(segment);
			if (branch != base_branches.end() && branch->second && !base_branches.contains(ancestor))
				CustomDetectorError(path + "/ParentTopic", "A final topic cannot acquire a new child branch");
		}
		if (const auto branch = base_branches.find(detector.path); branch != base_branches.end() && branch->second)
			CustomDetectorError(path + "/ParentTopic", "Select an existing topic branch that permits extensions");
		detector.path.emplace_back(CustomTopicNamespace, name);
		const auto& rootName = detector.path[foreign.size()].second;
		if (const auto [root, inserted] = roots.emplace(rootName, foreign); !inserted && root->second != foreign)
			CustomDetectorError(path + "/EventName", "Custom namespace root name is already in use");
		if (!topics.insert(detector.path).second)
			CustomDetectorError(path + "/EventName", "This topic already has a custom detector");
		detector.topic = CanonicalTopic(detector.path);
		catalog.push_back(std::move(detector));
	}
	return catalog;
}

pt::ptree CustomTopicChoices(const CustomDetectorCatalog& catalog)
{
	pt::ptree choices;
	std::set<TopicPath> branches;
	for (const auto& [path, final] : base_branches)
		if (!final)
			branches.insert(path);
	for (const auto& detector : catalog)
	{
		auto path = detector.path;
		while (!path.empty() && path.back().first == CustomTopicNamespace)
		{
			branches.insert(path);
			path.pop_back();
		}
	}
	for (const auto& path : branches)
		choices.push_back({"", pt::ptree(CanonicalTopic(path))});
	return choices;
}

std::map<std::string, std::string> CustomTopicAliases()
{
	std::map<std::string, std::string> aliases;
	for (const auto& [prefix, uri] : topic_aliases)
		if (!prefix.empty() && (uri == StandardTopicsNamespace || uri == CustomTopicNamespace))
			aliases.emplace(prefix, uri == StandardTopicsNamespace ? "tns1" : custom_prefix);
	return aliases;
}

const std::string& CustomDetectorTopicPrefix()
{
	return custom_prefix;
}

struct SubscriptionFilters
{
	TopicPredicate topic;
	ContentPredicate content;
};

static SubscriptionFilters ParseSubscriptionFilters(const EventRequest& event, const Namespaces& topic_namespaces,
		const std::vector<std::string>& topics)
{
	const auto* operation = event.operation;
	const auto& scope = event.scope;
	auto filter_scope = scope;
	const auto* filter = FindElement(*operation, event.uri.c_str(), "Filter", filter_scope);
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
	std::vector<ContentPredicate> content;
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
		else if (expanded == std::pair<std::string, std::string>{NotificationNamespace, "MessageContent"})
		{
			if (boost::trim_copy(node.get<std::string>("<xmlattr>.Dialect", "")) != ItemFilterDialect)
				unsupported.push_back(std::move(expanded));
			else
			{
				try
				{
					if (!utility::soap::Elements(node).empty())
						throw std::invalid_argument("MessageContent must contain a text expression");
					content.push_back(ParseItemFilter(node.data(), scope));
				}
				catch (const std::invalid_argument& error)
				{
					throw SubscriptionFault("wsnt:InvalidMessageContentExpressionFault", error.what());
				}
			}
		}
		else
			unsupported.push_back(std::move(expanded));
	}
	if (!unsupported.empty())
		throw SubscriptionFault("wsnt:InvalidFilterFault", "Unsupported filter elements", std::move(unsupported));
	if (!boost::trim_copy(filter->data()).empty())
		throw SubscriptionFault("wsnt:InvalidFilterFault", "Filter expressions must be elements", {{event.uri, "Filter"}});
	SubscriptionFilters result;
	if (!content.empty())
		result.content = [filters = std::move(content)](const NotificationMessage& message) {
			return std::ranges::all_of(filters, [&](const auto& filter) { return filter(message); });
		};
	if (expressions.empty())
		return result;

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

	const auto matches = [filters = std::move(filters)](const TopicPath& path) {
		return std::ranges::all_of(filters, [&](const auto& rules) { return MatchesTopic(rules, path); });
	};
	if (!std::ranges::any_of(topics, [&](const auto& topic) { return matches(ResolveTopicPath(topic, topic_namespaces)); }))
		throw SubscriptionFault("wsnt:TopicNotSupportedFault", "Topic expression selects no supported topic");
	result.topic = [matches, topic_namespaces](const std::string& topic) {
		try
		{
			return matches(ResolveTopicPath(topic, topic_namespaces));
		}
		catch (const std::invalid_argument&)
		{
			return false;
		}
	};
	return result;
}

TopicPredicate ParsePullPointTopicFilter(const pt::ptree& request, const Namespaces& topic_namespaces,
		const std::vector<std::string>& topics)
{
	EventRequest event;
	try
	{
		event = ReadEventRequest(request);
	}
	catch (const std::invalid_argument& error)
	{
		throw SubscriptionFault("wsnt:InvalidFilterFault", error.what());
	}
	if (event.uri != EventsNamespace || event.name != "CreatePullPointSubscription")
		throw SubscriptionFault("wsnt:InvalidFilterFault", "Invalid CreatePullPointSubscription element",
				{{EventsNamespace, "CreatePullPointSubscription"}});
	return ParseSubscriptionFilters(event, topic_namespaces, topics).topic;
}

void do_handler_request(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request);

pt::ptree EventCapabilities()
{
	pt::ptree capabilities;
	capabilities.put("<xmlattr>.WSSubscriptionPolicySupport", "false");
	capabilities.put("<xmlattr>.WSPausableSubscriptionManagerInterfaceSupport", "false");
	capabilities.put("<xmlattr>.MaxNotificationProducers", basic_notification ? 1 : 0);
	capabilities.put("<xmlattr>.MaxPullPoints", MaxPullPoints);
	capabilities.put("<xmlattr>.PersistentNotificationStorage", "false");
	return capabilities;
}

struct GetEventCapabilitiesHandler : utility::http::RequestHandlerBase
{
	GetEventCapabilitiesHandler()
		: RequestHandlerBase("GetServiceCapabilities", osrv::auth::SECURITY_LEVELS::PRE_AUTH) {}

	OVERLOAD_REQUEST_HANDLER
	{
		auto document = exns::to_ptree(request->content.string());
		auto event = ReadEventRequest(document);
		if (!utility::soap::Elements(*event.operation).empty() || utility::soap::HasText(*event.operation) ||
				utility::soap::HasAttributes(*event.operation))
			throw std::invalid_argument("GetServiceCapabilities requires an empty body element");
		pt::ptree content;
		content.add_child("tet:Capabilities", EventCapabilities());
		WriteEventResponse(*response, std::string(EventActions) + "GetServiceCapabilitiesResponse",
				event.message_id, "tet:GetServiceCapabilitiesResponse", content);
	}
};

static SubscriptionFilters ActiveFilters(const EventRequest& event)
{
	auto topics = supported_topics;
	if (const auto source = server_configs->event_source.lock())
	{
		const auto catalog = source->CustomDetectors();
		for (const auto& detector : *catalog)
			topics.push_back(detector.topic);
	}
	return ParseSubscriptionFilters(event, XML_NAMESPACES, topics);
}

static std::string SubscriptionAddress()
{
	return server_configs->PullPointAddress(EVENT_CONFIGS_TREE.get<unsigned short>("PullPoint.Port"),
			EVENT_CONFIGS_TREE.get<bool>("PullPoint.UseHttpServerPort"));
}

static void HandleProducer(const EventRequest& event, HttpServer::Response& response)
{
	if (event.name == "GetCurrentMessage")
		throw SubscriptionFault("wsnt:NoCurrentMessageOnTopicFault", "No current notification for the topic");
	if (!basic_notification)
		throw SubscriptionFault("wsnt:SubscribeCreationFailedFault", "Basic Notification is disabled");

	auto scope = event.scope;
	const auto* reference = FindElement(*event.operation, NotificationNamespace, "ConsumerReference", scope, false);
	auto addressScope = scope;
	const auto* address = reference ? FindElement(*reference, AddressingNamespace, "Address", addressScope, false) : nullptr;
	if (!address || !utility::soap::Elements(*address).empty())
		throw SubscriptionFault("wsnt:SubscribeCreationFailedFault", "Expected a ConsumerReference address");

	pt::ptree parameters;
	if (const auto* node = FindElement(*reference, AddressingNamespace, "ReferenceParameters", scope, false))
		for (const auto& [name, value] : utility::soap::Elements(*node))
		{
			auto parameterScope = scope;
			AddBindings(value, parameterScope);
			auto parameter = value;
			for (const auto& [prefix, uri] : parameterScope)
				parameter.put(pt::ptree::path_type(prefix.empty() ? "<xmlattr>/xmlns" :
						"<xmlattr>/xmlns:" + prefix, '/'), uri);
			parameter.put("<xmlattr>.xmlns:notifyAddressing", AddressingNamespace);
			parameter.put("<xmlattr>.notifyAddressing:IsReferenceParameter", "true");
			parameters.add_child(pt::ptree::path_type(name, '/'), parameter);
		}

	auto filters = ActiveFilters(event);
	const auto subscription = basic_notification->Subscribe(address->data(), std::move(parameters), TerminationTime(event),
			std::move(filters.topic), std::move(filters.content));
	pt::ptree result;
	result.put("wsnt:SubscriptionReference.wsa:Address", SubscriptionAddress() + subscription.path);
	result.put("wsnt:CurrentTime", subscription.current_time);
	result.put("wsnt:TerminationTime", subscription.termination_time);
	WriteEventResponse(response, std::string(ProducerActions) + "SubscribeResponse", event.message_id,
			"wsnt:SubscribeResponse", result);
}

// PullPoint handlers
struct CreatePullPointSubscriptionHandler : public utility::http::RequestHandlerBase
{
	CreatePullPointSubscriptionHandler()
			: utility::http::RequestHandlerBase("CreatePullPointSubscription", osrv::auth::SECURITY_LEVELS::READ_MEDIA)
	{
	}

	OVERLOAD_REQUEST_HANDLER
	{
		const auto document = exns::to_ptree(request->content.string());
		const auto event = ReadEventRequest(document);
		auto filters = ActiveFilters(event);
		const auto timing = TerminationTime(event);
		auto point = notifications_manager->CreatePullPoint(std::move(filters.topic), timing, std::move(filters.content));
		pt::ptree content;
		content.put("tet:SubscriptionReference.wsa:Address", SubscriptionAddress() + point->GetSubscriptionReference());
		content.put("wsnt:CurrentTime", point->GetLastRenew());
		content.put("wsnt:TerminationTime", point->GetTerminationTime());
		WriteEventResponse(*response, std::string(EventActions) + "CreatePullPointSubscriptionResponse",
				event.message_id, "tet:CreatePullPointSubscriptionResponse", content);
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
	auto document = exns::to_ptree(request->content.string());
	const auto event = ReadEventRequest(document);
	utility::auth::Authenticate(*server_configs, *request, document, osrv::auth::SECURITY_LEVELS::READ_MEDIA);
	const auto& reference = request->path;
	const bool push = reference.starts_with("/onvif/event_service/n");
	if (push && !basic_notification)
		throw SubscriptionFault("wsrf-r:ResourceUnknownFault", "Invalid notification subscription reference");
	if (!event.to.empty() && !compare_subscription_references(event.to, reference.substr(1)))
		throw SubscriptionFault("wsrf-r:ResourceUnknownFault", "Subscription reference does not match the request path");

	if (!push && event.uri == EventsNamespace && event.name == "PullMessages")
	{
		CheckEventAction(event, *request, PullActions);
		try
		{
			const auto [timeout, limit] = ParsePullMessagesRequest(document);
			notifications_manager->PullMessages(response, reference, event.message_id, timeout, limit);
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
	else if (event.uri == NotificationNamespace && event.name == "Renew")
	{
		CheckEventAction(event, *request, ManagerActions);
		const auto timing = TerminationTime(event, true);
		if (push)
		{
			const auto renewed = basic_notification->Renew(reference, timing);
			pt::ptree result;
			result.put("wsnt:TerminationTime", renewed.termination_time);
			result.put("wsnt:CurrentTime", renewed.current_time);
			WriteEventResponse(*response, std::string(ManagerActions) + "RenewResponse", event.message_id,
					"wsnt:RenewResponse", result);
		}
		else
			notifications_manager->Renew(response, reference, event.message_id, timing);
	}
	else if (event.uri == EventsNamespace && event.name == "SetSynchronizationPoint")
	{
		CheckEventAction(event, *request, PullActions);
		if (push)
			basic_notification->Synchronize(reference);
		else
			notifications_manager->SetSynchronizationPoint(reference);
		WriteEventResponse(*response, std::string(PullActions) + "SetSynchronizationPointResponse", event.message_id,
				"tet:SetSynchronizationPointResponse", {});
	}
	else if (event.uri == NotificationNamespace && event.name == "Unsubscribe")
	{
		CheckEventAction(event, *request, ManagerActions);
		if (push)
			basic_notification->Unsubscribe(reference);
		else
			notifications_manager->Unsubscribe(reference);
		WriteEventResponse(*response, std::string(ManagerActions) + "UnsubscribeResponse", event.message_id,
				"wsnt:UnsubscribeResponse", {});
	}
	else
		WriteEventFault(*response, {"", "Unsupported subscription operation"},
				SimpleWeb::StatusCode::client_error_bad_request);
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
		WriteEventFault(*response, fault);
	}
	catch (const std::exception& error)
	{
		log_->Warn(std::string("Invalid subscription request: ") + error.what());
		WriteEventFault(*response, {"", "Invalid subscription request"}, SimpleWeb::StatusCode::client_error_bad_request);
	}
}

// EVENTS SERVICE PORT
static pt::ptree BuildBaseEventProperties()
{
	auto configs_node = EVENT_CONFIGS_TREE.get_child(GetEventProperties);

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
		auto& properties = EventProperties(document, scope);
		auto topicScope = scope;
		auto* topics = &TopicSet(properties, topicScope);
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
		SetFilterDialects(properties, scope);
		return document;
	}
	namespace pt = boost::property_tree;
	auto envelope_tree = utility::soap::getEnvelopeTree(XML_NAMESPACES);
	envelope_tree.add("s:Header.wsa:To", "http://www.w3.org/2005/08/addressing/anonymous");
	envelope_tree.add("s:Header.wsa:Action",
										"http://www.onvif.org/ver10/events/wsdl/EventPortType/GetEventPropertiesResponse");

	pt::ptree response_tree;
	response_tree.add("tet:TopicNamespaceLocation", "http://www.onvif.org/onvif/ver10/topics/topicns.xml");
	response_tree.add("wsnt:FixedTopicSet", "true");

	auto& topics = response_tree.put_child("wstop:TopicSet", {});
	if (server_configs->device_io)
		MergeIoTopics(topics, XML_NAMESPACES);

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

	return root_tree;
}

struct GetEventPropertiesHandler : public utility::http::RequestHandlerBase
{
	GetEventPropertiesHandler()
			: utility::http::RequestHandlerBase("GetEventProperties", osrv::auth::SECURITY_LEVELS::READ_MEDIA)
	{
	}

	OVERLOAD_REQUEST_HANDLER
	{
		auto document = base_properties;
		if (const auto source = server_configs->event_source.lock())
			MergeCustomTopics(document, *source->CustomDetectors());
		std::ostringstream xml;
		pt::write_xml(xml, document);
		utility::http::fillResponseWithHeaders(*response, xml.str());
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
	try
	{
		exns::Parser tree;
		std::istringstream input(request->content.string());
		pt::read_xml(input, static_cast<pt::ptree&>(tree), pt::xml_parser::no_comments);
		const auto event = ReadEventRequest(tree);
		const bool producer = event.uri == NotificationNamespace &&
				(event.name == "Subscribe" || event.name == "GetCurrentMessage");
		const auto handler = std::find_if(handlers.begin(), handlers.end(), [&](const auto& entry) {
			return event.uri == EventsNamespace && entry->get_name() == event.name;
		});
		if (!producer && handler == handlers.end())
		{
			WriteEventFault(*response, {"", "Unsupported Event operation"}, SimpleWeb::StatusCode::client_error_bad_request);
			return;
		}
		CheckEventAction(event, *request, producer ? ProducerActions : EventActions);
		const auto role = utility::auth::Authenticate(*server_configs, *request, tree,
				producer ? osrv::auth::SECURITY_LEVELS::READ_MEDIA : (*handler)->get_security_level());
		server_configs->journal->Client("ONVIF", request->remote_endpoint().address().to_string(),
				role == osrv::auth::USER_TYPE::ADMIN ? "administrator" :
				role == osrv::auth::USER_TYPE::OPERATOR ? "operator" :
				role == osrv::auth::USER_TYPE::USER ? "user" : "unauthenticated");
		if (producer)
			HandleProducer(event, *response);
		else
			(**handler)(response, request);
	}
	catch (const utility::auth::Rejected& error)
	{
		server_configs->journal->Add("warn", "client", "ONVIF",
				"Authentication or access check rejected a request from " +
						request->remote_endpoint().address().to_string());
		log_->Error(error.what());
		utility::auth::Reject(*response, *server_configs, error);
	}
	catch (const SubscriptionFault& fault)
	{
		WriteEventFault(*response, fault);
	}
	catch (const pt::xml_parser_error&)
	{
		WriteEventFault(*response, {"", "Invalid SOAP XML"}, SimpleWeb::StatusCode::client_error_bad_request);
	}
	catch (const std::invalid_argument& error)
	{
		WriteEventFault(*response, {"", error.what()}, SimpleWeb::StatusCode::client_error_bad_request);
	}
	catch (const std::exception& error)
	{
		log_->Error(std::string("Event service request failed: ") + error.what());
		server_configs->journal->Add("error", "system", "ONVIF events", "Event service request failed; see process log");
		WriteEventFault(*response, {"", "Event service request failed"});
	}
}

void init_service(HttpServer& srv, const osrv::ServerConfigs& server_configs_instance, const std::string& configs_path,
									ILogger& logger, const std::shared_ptr<EventSource>& source,
									const std::vector<EventGeneratorRegistration>& generators,
									const utility::media::ChannelTopology& topology)
{
	if (log_ != nullptr)
		return log_->Error("EventService is already inited!");

	log_ = &logger;
	log_->Info("Initiating Event service...");


	server_configs = &server_configs_instance;

	CONFIGS_PATH = configs_path;

	// getting service's configs
	pt::read_json(configs_path + EVENT_CONFIGS_FILE, EVENT_CONFIGS_TREE);

	auto namespaces_tree = EVENT_CONFIGS_TREE.get_child("Namespaces");
	for (const auto& n : namespaces_tree)
		XML_NAMESPACES.insert({n.first, n.second.get_value<std::string>()});
	XML_NAMESPACES["osrv"] = PtzTopicNamespace;
	for (int suffix = 2; XML_NAMESPACES.contains(custom_prefix) &&
			XML_NAMESPACES.at(custom_prefix) != CustomTopicNamespace; ++suffix)
		custom_prefix = CustomTopicPrefix + std::to_string(suffix);
	XML_NAMESPACES[custom_prefix] = CustomTopicNamespace;
	XML_NAMESPACES["tns1"] = StandardTopicsNamespace;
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

	base_properties = BuildBaseEventProperties();
	Namespaces baseScope;
	auto& properties = EventProperties(base_properties, baseScope);
	auto& topics = TopicSet(properties, baseScope);
	topic_aliases = XML_NAMESPACES;
	topic_aliases[""] = CustomTopicNamespace;
	CollectBranches(topics, baseScope);
	if (EVENT_CONFIGS_TREE.get_child_optional("CustomDetectors") ||
			EVENT_CONFIGS_TREE.get_child_optional("BasicNotification"))
	{
		std::ifstream config(CONFIGS_PATH + EVENT_CONFIGS_FILE);
		const std::string json{std::istreambuf_iterator<char>(config), std::istreambuf_iterator<char>()};
		utility::ValidateConfig(EVENT_CONFIGS_FILE, json);
		if (EVENT_CONFIGS_TREE.get_child_optional("CustomDetectors"))
			source->CommitCustomDetectors(PrepareCustomDetectors(EVENT_CONFIGS_TREE), {}, {});
	}

	notifications_manager->Run();
	if (EVENT_CONFIGS_TREE.get<bool>("BasicNotification.Enabled", false))
		basic_notification = std::make_unique<BasicNotification>(source, logger,
				EVENT_CONFIGS_TREE.get_child("BasicNotification"), XML_NAMESPACES);

	// event service handlers
	handlers.emplace_back(new GetEventPropertiesHandler{});
	handlers.emplace_back(new GetEventCapabilitiesHandler{});

	// PullPoint handlers
	handlers.emplace_back(new CreatePullPointSubscriptionHandler{});

	srv.resource["/onvif/event_service"]["POST"] = EventServiceHandler;
	srv.resource[R"(^/onvif/event_service/custom-topics\.xml$)"]["GET"] =
			[weak = std::weak_ptr(source)](auto response, auto) {
				if (const auto events = weak.lock())
				{
					std::ostringstream xml;
					pt::write_xml(xml, CustomNamespaceDefinition(*events->CustomDetectors()));
					response->write(SimpleWeb::StatusCode::success_ok, xml.str(),
							{{"Content-Type", "application/xml; charset=utf-8"}});
				}
			};

	// use this pattern to register a default handler for the Pullpoint requests
	// NOTE: this path pattern should be match the one generated
	// in the NotificationsManager for a new subscription
	const std::string SUBSCRIPTIONS_REFERENCES = "/onvif/event_service/[sn]([0-9]+)";

	bool useOwnPort = !EVENT_CONFIGS_TREE.get<bool>("PullPoint.UseHttpServerPort");
	if (useOwnPort)
	{
		auto ownPort = EVENT_CONFIGS_TREE.get<unsigned short>("PullPoint.Port");
		subscription_listener.server.reset(new osrv::HttpServer());
		subscription_listener.server->config.address = server_configs_instance.ipv4_address_;
		subscription_listener.server->config.port = ownPort;
		if (server_configs_instance.AdvertiseHttps())
			subscription_listener.server->tls_context = utility::MakeTlsContext(server_configs_instance.tls_certificate_,
					server_configs_instance.tls_private_key_, server_configs_instance.advertised_ipv4_);
		subscription_listener.server->resource[SUBSCRIPTIONS_REFERENCES]["POST"] = PullPointPortDefaultHandler;

		const auto context = std::make_shared<boost::asio::io_context>();
		subscription_listener.server->io_service = context;
		subscription_listener.server->start();
		subscription_listener.worker = std::jthread([context] { context->run(); });
	}
	else
	{

		srv.resource[SUBSCRIPTIONS_REFERENCES]["POST"] = PullPointPortDefaultHandler;
	}

} // init service

void stop_service()
{
	subscription_listener.Stop();
	basic_notification.reset();
	notifications_manager.reset();
	subscription_listener.server.reset();
}

} // namespace event
} // namespace osrv
