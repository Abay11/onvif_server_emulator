#pragma once

#include "boost/property_tree/ptree_fwd.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace
{
using StringPairsList_t = std::vector<std::pair<std::string, std::string>>;
}

namespace osrv::event
{

inline constexpr char ConcreteTopicDialect[] = "http://docs.oasis-open.org/wsn/t-1/TopicExpression/Concrete";
inline constexpr char ConcreteSetTopicDialect[] = "http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet";

using TopicPredicate = std::function<bool(const std::string&)>;
using TopicPath = std::vector<std::pair<std::string, std::string>>;
struct TopicRule
{
	TopicPath path;
	bool subtree;
};

bool IsNCName(const std::string& value);
TopicPath ResolveTopicPath(const std::string& path, const std::map<std::string, std::string>& namespaces);
std::vector<TopicRule> ParseTopicExpression(const std::string& expression,
		const std::map<std::string, std::string>& namespaces, bool concrete_set);
bool MatchesTopic(const std::vector<TopicRule>& rules, const TopicPath& topic);

class EventPropertiesSerializer
{
public:
	// topic example: "tns1:Device/Trigger/DigitalInput"
	EventPropertiesSerializer(const std::string& topic,
														const StringPairsList_t& source_properties, // pairs of name and type
													 const StringPairsList_t& data_properties,
													 bool is_property = true,
				const StringPairsList_t& data_elements = {});

	boost::property_tree::ptree Ptree() const;
	std::string Name() const;
	std::string Path() const;

private:
	const std::string topic_;
	const StringPairsList_t& source_properties_;
	const StringPairsList_t& data_properties_;
	bool is_property_;
	StringPairsList_t data_elements_;
};
} // namespace osrv::event
