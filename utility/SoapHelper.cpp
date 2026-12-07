#include "SoapHelper.h"
#include "XmlParser.h"

#include <boost/property_tree/ptree.hpp>

#include <algorithm>
#include <map>
#include <glib.h>

namespace pt = boost::property_tree;

namespace utility
{
namespace soap
{

// The helper function returns a pthree object formatted by Soap rules with passed xml namespaces
boost::property_tree::ptree getEnvelopeTree(const std::map<std::string, std::string>& xmlns)
{
	boost::property_tree::ptree envelope_tree;

	envelope_tree.put("s:Header", "");

	for (auto it : xmlns)
	{
		envelope_tree.put("<xmlattr>.xmlns:" + it.first, it.second);
	}

	return envelope_tree;
}

namespace
{
template<typename Scope>
bool MatchesInScope(const pt::ptree::value_type& element, std::string_view local, std::string_view uri,
					const Scope& scope)
{
	if (exns::get_element_without_ns(element.first) != local)
		return false;
	const auto colon = element.first.find(':');
	auto declaration = std::string("<xmlattr>/xmlns");
	if (colon != std::string::npos)
		declaration += ":" + element.first.substr(0, colon);
	const pt::ptree::path_type path(declaration, '/');
	for (const pt::ptree* node : scope)
		if (const auto value = node->get_optional<std::string>(path))
			return *value == uri;
	return false;
}
} // namespace

bool Matches(const pt::ptree::value_type& element, std::string_view local, std::string_view uri,
			 std::initializer_list<const pt::ptree*> scope)
{
	return MatchesInScope(element, local, uri, scope);
}

bool HasText(const pt::ptree& node)
{
	return node.data().find_first_not_of(" \t\r\n") != std::string::npos;
}

bool HasAttributes(const pt::ptree& node)
{
	const auto attributes = node.get_child_optional("<xmlattr>");
	return attributes && std::ranges::any_of(*attributes, [](const auto& attribute) {
		return attribute.first != "xmlns" && !attribute.first.starts_with("xmlns:");
	});
}

OperationRequest ReadOperation(const pt::ptree& document, std::string_view name, std::string_view uri)
{
	if (document.size() != 1)
		throw RequestFault::TagMismatch;
	const auto& envelope = document.front();
	if (!Matches(envelope, "Envelope", SoapNamespace, {&envelope.second}))
		throw RequestFault::TagMismatch;

	auto contents = Elements(envelope.second);
	auto body = contents.begin();
	if (body != contents.end() && Matches(*body, "Header", SoapNamespace, {&body->second, &envelope.second}))
		++body;
	if (body == contents.end() || !Matches(*body, "Body", SoapNamespace, {&body->second, &envelope.second}))
		throw RequestFault::TagMismatch;
	if (std::next(body) != contents.end() || HasText(envelope.second))
		throw RequestFault::InvalidArgs;

	auto operations = Elements(body->second);
	const auto operation = operations.begin();
	if (operation == operations.end() ||
			!Matches(*operation, name, uri, {&operation->second, &body->second, &envelope.second}))
		throw RequestFault::TagMismatch;
	if (std::next(operation) != operations.end() || HasText(body->second) ||
			HasText(operation->second) || HasAttributes(operation->second))
		throw RequestFault::InvalidArgs;
	return {&envelope.second, &body->second, &operation->second};
}

void AddRequestFault(pt::ptree& body, RequestFault fault)
{
	const bool tagMismatch = fault == RequestFault::TagMismatch;
	body.put("s:Fault.s:Code.s:Value", "s:Sender");
	body.put("s:Fault.s:Code.s:Subcode.s:Value", tagMismatch ? "ter:TagMismatch" : "ter:InvalidArgs");
	body.put("s:Fault.s:Reason.s:Text", tagMismatch ? "Tag Mismatch" : "Invalid Args");
	body.put("s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
}

void AddFault(pt::ptree& body, std::string_view code, std::string_view subcode, std::string_view detail,
			  std::string_view reason)
{
	body.put("s:Fault.s:Code.s:Value", std::string(code));
	body.put("s:Fault.s:Code.s:Subcode.s:Value", std::string(subcode));
	if (!detail.empty())
		body.put("s:Fault.s:Code.s:Subcode.s:Subcode.s:Value", std::string(detail));
	body.put("s:Fault.s:Reason.s:Text", std::string(reason));
	body.put("s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
}

ArgumentReader::ArgumentReader(const OperationRequest& request)
	: ArgumentReader(std::vector{request.operation, request.body, request.envelope})
{
}

ArgumentReader::ArgumentReader(std::vector<const Tree*> scope) : scope_(std::move(scope))
{
	next_ = Node().begin();
	end_ = Node().end();
	if (next_ != end_ && next_->first == "<xmlattr>")
		++next_;
}

std::optional<ArgumentReader> ArgumentReader::Optional(std::string_view name, std::string_view ns)
{
	if (next_ == end_ || exns::get_element_without_ns(next_->first) != name)
		return std::nullopt;
	auto scope = scope_;
	scope.insert(scope.begin(), &next_->second);
	if (!MatchesInScope(*next_, name, ns, scope))
		throw RequestFault::TagMismatch;
	++next_;
	return ArgumentReader(std::move(scope));
}

ArgumentReader ArgumentReader::Required(std::string_view name, std::string_view ns)
{
	auto element = Optional(name, ns);
	if (!element)
		throw RequestFault::InvalidArgs;
	return std::move(*element);
}

std::string ArgumentReader::Text(std::size_t limit) const
{
	Finish();
	const auto& value = Node().data();
	if (HasAttributes(Node()) || !g_utf8_validate(value.data(), value.size(), nullptr) ||
		static_cast<std::size_t>(g_utf8_strlen(value.data(), value.size())) > limit)
		throw RequestFault::InvalidArgs;
	return value;
}

void ArgumentReader::Finish() const
{
	if (next_ != end_)
		throw RequestFault::InvalidArgs;
}

void ArgumentReader::Contents(bool allowAttributes) const
{
	if (HasText(Node()) || (!allowAttributes && HasAttributes(Node())))
		throw RequestFault::InvalidArgs;
}

bool CheckAction(const OperationRequest& request, std::string_view contentType, std::string_view expected)
{
	constexpr auto addressing = "http://www.w3.org/2005/08/addressing";
	const auto& first = request.envelope->front();
	if (Matches(first, "Header", SoapNamespace, {&first.second, request.envelope}))
	{
		bool seen = false;
		for (const auto& action : Elements(first.second))
			if (Matches(action, "Action", addressing, {&action.second, &first.second, request.envelope}))
			{
				if (seen || action.second.data() != expected || !Elements(action.second).empty())
					return false;
				seen = true;
			}
	}

	const auto trim = [](std::string_view value) {
		const auto first = value.find_first_not_of(" \t");
		return first == std::string_view::npos ? std::string_view{} :
			value.substr(first, value.find_last_not_of(" \t") - first + 1);
	};
	bool seen = false;
	for (auto start = contentType.find(';'); start != std::string_view::npos;)
	{
		const auto end = contentType.find(';', start + 1);
		const auto parameter = trim(contentType.substr(start + 1, end - start - 1));
		const auto equals = parameter.find('=');
		if (equals != std::string_view::npos &&
			g_ascii_strcasecmp(std::string(trim(parameter.substr(0, equals))).c_str(), "action") == 0)
		{
			auto action = trim(parameter.substr(equals + 1));
			if (action.size() > 1 && action.front() == '"' && action.back() == '"')
				action = action.substr(1, action.size() - 2);
			if (seen || action != expected)
				return false;
			seen = true;
		}
		start = end;
	}
	return true;
}

void jsonNodeToXml(const pt::ptree& jsonNode, pt::ptree& xmlNode, const std::string nsPrefix,
									 ElementsProcessor processor)
{
	auto ns = nsPrefix.empty() ? "" : nsPrefix + ":";

	for (auto i : jsonNode)
	{
		// it's a JSON object
		if (i.second.size())
		{
			pt::ptree node;
			jsonNodeToXml(i.second, node, nsPrefix, processor);
			xmlNode.add_child(ns + i.first, node);
		}
		// it's just a value
		else
		{
			std::string element = i.first;
			std::string elementData = i.second.get_value<std::string>();

			// processor could somehow change elements or elements' data,
			// for example add some prefix, or dynamic generated xml ns
			processor(element, elementData);

			xmlNode.add(ns + element, elementData);
		}
	}
}

} // namespace soap

} // namespace utility
