#include "SoapHelper.h"
#include "XmlParser.h"

#include <boost/property_tree/ptree.hpp>

#include <algorithm>
#include <map>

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

bool Matches(const pt::ptree::value_type& element, std::string_view local, std::string_view uri,
						 std::initializer_list<const pt::ptree*> scope)
{
	if (exns::get_element_without_ns(element.first) != local)
		return false;
	const auto colon = element.first.find(':');
	auto declaration = std::string("<xmlattr>/xmlns");
	if (colon != std::string::npos)
		declaration += ":" + element.first.substr(0, colon);
	const pt::ptree::path_type path(declaration, '/');
	for (const auto* node : scope)
		if (const auto value = node->get_optional<std::string>(path))
			return *value == uri;
	return false;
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
