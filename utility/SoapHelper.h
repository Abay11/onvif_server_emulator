#pragma once

#include "../HttpServerFwd.h"

#include <boost/property_tree/ptree.hpp>

#include <functional>
#include <initializer_list>
#include <ranges>
#include <string_view>
#include <map>
#include <string>

namespace utility
{
namespace soap
{

boost::property_tree::ptree getEnvelopeTree(const std::map<std::string, std::string>& xmlns);

inline constexpr auto SoapNamespace = "http://www.w3.org/2003/05/soap-envelope";

enum class RequestFault { TagMismatch, InvalidArgs };

struct OperationRequest
{
	const boost::property_tree::ptree* envelope;
	const boost::property_tree::ptree* body;
	const boost::property_tree::ptree* operation;
};

bool Matches(const boost::property_tree::ptree::value_type& element, std::string_view local, std::string_view uri,
			 std::initializer_list<const boost::property_tree::ptree*> scope);
bool HasText(const boost::property_tree::ptree& node);
bool HasAttributes(const boost::property_tree::ptree& node);
OperationRequest ReadOperation(const boost::property_tree::ptree& document, std::string_view name, std::string_view uri);
void AddRequestFault(boost::property_tree::ptree& body, RequestFault fault);

inline auto Elements(const boost::property_tree::ptree& node)
{
	return node | std::views::filter([](const auto& child) { return child.first != "<xmlattr>"; });
}

using ElementsProcessor = std::function<void(std::string&, std::string&)>;

inline void DefaultProcessor(const std::string& element, const std::string& value)
{
}

//@xmlNode a node writing to
//@jsonNode a node to read from
//@nsPrefix a prefix would be prepend to every element
//@ElementsProcessor may be used to add or modify elements values
void jsonNodeToXml(const boost::property_tree::ptree& jsonNode, boost::property_tree::ptree& xmlNode,
									 const std::string nsPrefix = "", ElementsProcessor processor = DefaultProcessor);

} // namespace soap
} // namespace utility