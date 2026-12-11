#include "EventService.h"

#include <boost/property_tree/ptree.hpp>

#include <boost/algorithm/string.hpp>
#include <glib.h>
#include <sstream>
#include <stdexcept>

namespace pt = boost::property_tree;

namespace osrv::event
{
namespace
{
bool IsNameStart(gunichar c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
			(c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xF6) || (c >= 0xF8 && c <= 0x2FF) ||
			(c >= 0x370 && c <= 0x37D) || (c >= 0x37F && c <= 0x1FFF) || (c >= 0x200C && c <= 0x200D) ||
			(c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) || (c >= 0x3001 && c <= 0xD7FF) ||
			(c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0xEFFFF);
}

} // namespace

bool IsNCName(const std::string& value)
{
	if (value.empty() || !g_utf8_validate(value.data(), value.size(), nullptr) ||
			!IsNameStart(g_utf8_get_char(value.c_str())))
		return false;
	for (auto ch = g_utf8_next_char(value.c_str()); *ch; ch = g_utf8_next_char(ch))
	{
		auto c = g_utf8_get_char(ch);
		if (!IsNameStart(c) && !(c >= '0' && c <= '9') && c != '-' && c != '.' && c != 0xB7 &&
				!(c >= 0x300 && c <= 0x36F) && !(c >= 0x203F && c <= 0x2040))
			return false;
	}
	return true;
}

TopicPath ResolveTopicPath(const std::string& expression, const std::map<std::string, std::string>& namespaces)
{
	if (expression.empty() || expression.ends_with('/'))
		throw std::invalid_argument("Empty topic path or trailing slash");

	TopicPath result;
	std::istringstream parts(expression);
	std::string part, uri;
	while (std::getline(parts, part, '/'))
	{
		const auto colon = part.find(':');
		const auto local = part.substr(colon == std::string::npos ? 0 : colon + 1);
		if (!IsNCName(local))
			throw std::invalid_argument("Invalid topic QName");
		if (colon != std::string::npos)
		{
			const auto prefix = part.substr(0, colon);
			const auto binding = namespaces.find(prefix);
			if (!IsNCName(prefix) || binding == namespaces.end() || binding->second.empty())
				throw std::invalid_argument("Invalid or unbound topic prefix");
			uri = binding->second;
		}
		else if (result.empty())
		{
			if (auto binding = namespaces.find(""); binding != namespaces.end())
				uri = binding->second;
		}
		result.emplace_back(uri, local);
	}
	return result;
}

std::vector<TopicRule> ParseTopicExpression(const std::string& expression,
		const std::map<std::string, std::string>& namespaces, bool concrete_set)
{
	std::vector<TopicRule> rules;
	std::istringstream alternatives(expression);
	for (std::string part; std::getline(alternatives, part, '|');)
	{
		boost::trim_if(part, boost::is_any_of(" \t\r\n"));
		const bool subtree = part.ends_with("//.");
		if (!concrete_set && (subtree || !rules.empty()))
			throw std::invalid_argument("Concrete requires one exact topic path");
		if (subtree)
			part.resize(part.size() - 3);
		rules.push_back({ResolveTopicPath(part, namespaces), subtree});
	}
	if (rules.empty() || expression.ends_with('|'))
		throw std::invalid_argument("Empty topic expression or alternative");
	return rules;
}

bool MatchesTopic(const std::vector<TopicRule>& rules, const TopicPath& topic)
{
	return std::ranges::any_of(rules, [&](const auto& rule) {
		return topic.size() >= rule.path.size() && (rule.subtree || topic.size() == rule.path.size()) &&
				std::equal(rule.path.begin(), rule.path.end(), topic.begin());
	});
}

EventPropertiesSerializer::EventPropertiesSerializer(const std::string& topic,
																										 const StringPairsList_t& source_properties,
																										 const StringPairsList_t& data_properties, bool is_property,
				const StringPairsList_t& data_elements)
		: topic_(topic), source_properties_(source_properties), data_properties_(data_properties),
				is_property_(is_property), data_elements_(data_elements)
{
	if (topic_.empty())
		throw std::runtime_error("Topic is empty");

	if (source_properties_.empty())
		throw std::runtime_error("Source properties are empty");
}

std::string EventPropertiesSerializer::Name() const
{
	auto last_delim_pos = topic_.find_last_of('/');
	if (last_delim_pos == std::string_view::npos)
	{
		last_delim_pos = 0;
	}
	else
	{
		++last_delim_pos;
	}

	return topic_.substr(last_delim_pos).data();
}

std::string EventPropertiesSerializer::Path() const
{
	auto last_delim_pos = topic_.find_last_of('/');
	if (last_delim_pos == std::string_view::npos)
	{
		return {};
	}

	std::string path = topic_.substr(0, last_delim_pos).data();
	std::replace(path.begin(), path.end(), '/', '.');
	return path;
}

boost::property_tree::ptree EventPropertiesSerializer::Ptree() const
{
	pt::ptree p;

	if (topic_.empty())
		return p;

	auto node_name = Name();

	p.add(node_name + ".<xmlattr>.wstop:topic", "true");

	if (source_properties_.size() < 1)
		throw std::runtime_error("source properties is empty");

	p.add(node_name + ".tt:MessageDescription.<xmlattr>.IsProperty", is_property_);
	for (auto [prop_name, prop_type] : source_properties_)
	{
		pt::ptree item_props;
		item_props.add("<xmlattr>.Name", prop_name);
		item_props.add("<xmlattr>.Type", prop_type);
		p.add_child(node_name + ".tt:MessageDescription.tt:Source.tt:SimpleItemDescription", item_props);
	}

	for (auto [prop_name, prop_type] : data_properties_)
	{
		pt::ptree item_props;
		item_props.add("<xmlattr>.Name", prop_name);
		item_props.add("<xmlattr>.Type", prop_type);
		p.add_child(node_name + ".tt:MessageDescription.tt:Data.tt:SimpleItemDescription", item_props);
	}

	for (const auto& [name, type] : data_elements_)
	{
		pt::ptree item;
		item.put("<xmlattr>.Name", name);
		item.put("<xmlattr>.Type", type);
		p.add_child(node_name + ".tt:MessageDescription.tt:Data.tt:ElementItemDescription", item);
	}
	if (data_properties_.empty() && data_elements_.empty())
		p.put_child(node_name + ".tt:MessageDescription.tt:Data", {});

	return p;
}
} // namespace osrv::event
