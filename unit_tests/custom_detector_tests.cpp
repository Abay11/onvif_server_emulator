#include "../utility/CustomDetector.h"

#include "../utility/ConfigValidation.h"
#include <boost/property_tree/json_parser.hpp>
#include <boost/test/unit_test.hpp>
#include <sstream>

namespace
{
using namespace osrv::event;
using Tree = boost::property_tree::ptree;

Tree Parse(const char* json)
{
	std::istringstream input(json);
	Tree tree;
	boost::property_tree::read_json(input, tree);
	return tree;
}
} // namespace

BOOST_AUTO_TEST_SUITE(custom_detector)

BOOST_AUTO_TEST_CASE(typed_values_and_field_errors)
{
	const auto definition = Parse(R"({
		"Id":"test","Name":"Test","EventName":"Test","ParentTopic":"Lab",
		"Data":[
			{"Name":"Minimum","Type":"int","Mode":"fixed","Value":"-2147483648"},
			{"Name":"Maximum","Type":"int","Mode":"range","Min":"2147483647","Max":"2147483647"},
			{"Name":"Wide","Type":"double","Mode":"range","Min":"-1.7976931348623157e308","Max":"1.7976931348623157e308"},
			{"Name":"Precise","Type":"double","Mode":"fixed","Value":"1.2345678901234567"},
			{"Name":"Flag","Type":"boolean","Mode":"set","Values":["1"]},
			{"Name":"Text","Type":"string","Mode":"set","Values":["<&\"\t\n\r"]},
			{"Name":"Empty","Type":"string","Mode":"fixed","Value":""}
		]
	})");
	const auto detector = ReadCustomDetector(definition, "/CustomDetectors/0");
	std::mt19937 random(17);
	BOOST_CHECK_EQUAL(detector.data[0].Sample(random), "-2147483648");
	BOOST_CHECK_EQUAL(detector.data[1].Sample(random), "2147483647");
	for (int draw = 0; draw < 100; ++draw)
		BOOST_CHECK(std::isfinite(std::stod(detector.data[2].Sample(random))));
	BOOST_CHECK_EQUAL(detector.data[3].Sample(random), "1.2345678901234567");
	BOOST_CHECK_EQUAL(detector.data[4].Sample(random), "true");
	BOOST_CHECK_EQUAL(detector.data[5].Sample(random), "<&\"\t\n\r");
	BOOST_CHECK(detector.data[6].Sample(random).empty());
	BOOST_CHECK_EQUAL(detector.data[0].XsdType(), "xs:int");
	BOOST_CHECK_EQUAL(detector.data[2].XsdType(), "xs:double");
	BOOST_CHECK_EQUAL(detector.data[4].XsdType(), "xs:boolean");
	BOOST_CHECK_EQUAL(detector.data[5].XsdType(), "xs:string");

	for (const auto& [index, key, value] :
			 std::vector<std::tuple<int, std::string, std::string>>{{0, "Value", "-2147483649"},
																															{1, "Max", "2147483648"},
																															{1, "Max", "1"},
																															{2, "Max", "INF"},
																															{3, "Value", "NaN"},
																															{5, "Values", ""},
																															{6, "Name", "Text"}})
	{
		auto invalid = definition;
		auto field = invalid.get_child("Data").begin();
		std::advance(field, index);
		field->second.put_child(key, Tree(value));
		const auto path = "/CustomDetectors/0/Data/" + std::to_string(index) + "/" + key;
		BOOST_CHECK_EXCEPTION(
				ReadCustomDetector(invalid, "/CustomDetectors/0"), utility::ConfigValidationError,
				[&](const auto& error) { return error.issues.front().second.template get<std::string>("path") == path; });
	}
}

BOOST_AUTO_TEST_CASE(source_choices_and_routing)
{
	auto analytics = Parse(R"({
		"Analytics": [
			{"token":"CfgA","rules":[{"Name":"Shared"}]},
			{"token":"CfgB","rules":[{"Name":"Shared"}]}
		],
		"VideoSource": [
			{"SourceToken":"VideoA","CompatibleAnalyticsConfigurations":["CfgA"]},
			{"SourceToken":"VideoB","CompatibleAnalyticsConfigurations":["CfgA","CfgB"]}
		]
	})");
	const ChannelSources channels{{"ChannelA", {"VideoA", "A"}}, {"ChannelB", {"VideoB", "B"}}};
	const auto definition = Parse(R"({
		"Id":"test","Name":"Bindings","EventName":"Test","ParentTopic":"Lab",
		"Source":[
			{"Name":"Location","Kind":"fixed","Value":"Lab"},
			{"Name":"Origin","Kind":"channel","Value":"ChannelB"},
			{"Name":"Camera","Kind":"videoSource","Value":"VideoB"},
			{"Name":"Config","Kind":"analytics","Value":"CfgB","VideoSource":"VideoB"},
			{"Name":"Rule","Kind":"rule","Value":"Shared","VideoSource":"VideoB","Configuration":"CfgB"}
		]
	})");
	auto detector = ReadCustomDetector(definition, "/CustomDetectors/0");
	const auto choices = CustomSourceChoices(channels, analytics);
	const auto message = ResolveCustomSources(detector, choices, "/CustomDetectors/0");
	BOOST_CHECK_EQUAL(message.VideoSource(), "VideoB");
	BOOST_CHECK_EQUAL(message.analytics_configuration, "CfgB");
	BOOST_CHECK_EQUAL(message.source_item_descriptions[0].second, "Lab");
	BOOST_CHECK_EQUAL(message.source_item_descriptions[4].second, "Shared");
	BOOST_CHECK_EQUAL(detector.source[0].XsdType(), "xs:string");
	BOOST_CHECK_EQUAL(detector.source[2].XsdType(), "tt:ReferenceToken");
	BOOST_CHECK_EQUAL(detector.source[3].XsdType(), "tt:ReferenceToken");
	BOOST_CHECK_EQUAL(detector.source[4].XsdType(), "xs:string");

	detector.source[4].configuration = "CfgA";
	BOOST_CHECK_THROW(ResolveCustomSources(detector, choices, "/CustomDetectors/0"), utility::ConfigValidationError);
	detector.source[4].configuration = "CfgB";
	detector.source[1].value = "ChannelA";
	BOOST_CHECK_THROW(ResolveCustomSources(detector, choices, "/CustomDetectors/0"), utility::ConfigValidationError);
	detector.source[1].value = "ChannelB";
	analytics.get_child("Analytics").back().second.get_child("rules").clear();
	BOOST_CHECK_THROW(ResolveCustomSources(detector, CustomSourceChoices(channels, analytics), "/CustomDetectors/0"),
										utility::ConfigValidationError);
}

BOOST_AUTO_TEST_SUITE_END()
