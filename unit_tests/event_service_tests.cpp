#include "../utility/ItemFilter.h"
#include <boost/test/unit_test.hpp>

#include "../onvif_services/event_service.h"
#include "../onvif_services/pullpoint/pull_point.h"

#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

using namespace osrv::event;

BOOST_AUTO_TEST_CASE(EventPropertiesSerializerTest1)
{
	StringPairsList_t source_props = {{"InputToken", "tt:ReferenceToken"}};
	StringPairsList_t data_props = {{"LogicalState", "xs:boolean"}};
	EventPropertiesSerializer serializer{"tns1:Device/Trigger/DigitalInput", source_props, data_props};
	BOOST_TEST("DigitalInput" == serializer.Name());
	BOOST_TEST("tns1:Device.Trigger" == serializer.Path());
	BOOST_TEST("true" == serializer.Ptree().get<std::string>("DigitalInput.tt:MessageDescription.<xmlattr>.IsProperty"));
}

BOOST_AUTO_TEST_CASE(EventPropertiesSerializerTest2)
{
	StringPairsList_t source_props = {{"InputToken", "tt:ReferenceToken"}};
	StringPairsList_t data_props = {{"LogicalState", "xs:boolean"}};
	EventPropertiesSerializer serializer{"DigitalInput", source_props, data_props};
	BOOST_TEST("DigitalInput" == serializer.Name());
	BOOST_TEST("" == serializer.Path());
}

#include <boost/property_tree/json_parser.hpp>
#include <iostream>
#include <sstream>

BOOST_AUTO_TEST_CASE(EventPropertiesSerializerTest3)
{
	StringPairsList_t source_props = {{"InputToken", "tt:ReferenceToken"}, {"SomeConfig", "tt:Reference"}};
	StringPairsList_t data_props = {{"LogicalState", "xs:boolean"}};

	EventPropertiesSerializer serializer("tns1:Device/Trigger/DigitalInput", source_props, data_props);

	auto res_tree = serializer.Ptree();

	auto source_item_descriptions_tree = res_tree.get_child("DigitalInput.tt:MessageDescription.tt:Source");
	BOOST_TEST("InputToken" == source_item_descriptions_tree.front().second.get<std::string>("<xmlattr>.Name"));
	BOOST_TEST("tt:ReferenceToken" == source_item_descriptions_tree.front().second.get<std::string>("<xmlattr>.Type"));
	BOOST_TEST("SomeConfig" == source_item_descriptions_tree.back().second.get<std::string>("<xmlattr>.Name"));

	BOOST_TEST(
			"LogicalState" ==
			res_tree.get<std::string>("DigitalInput.tt:MessageDescription.tt:Data.tt:SimpleItemDescription.<xmlattr>.Name"));
	BOOST_TEST("xs:boolean" == res_tree.get<std::string>(
																 "DigitalInput.tt:MessageDescription.tt:Data.tt:SimpleItemDescription.<xmlattr>.Type"));
}

namespace
{
auto ParseFilter(const std::string& filter)
{
	std::istringstream xml(
			"<s:Envelope xmlns:s='http://www.w3.org/2003/05/soap-envelope' "
			"xmlns:e='http://www.onvif.org/ver10/events/wsdl' xmlns:n='http://docs.oasis-open.org/wsn/b-2' "
			"xmlns:t='urn:wrong'><s:Body><e:CreatePullPointSubscription xmlns:a='urn:topics'>" +
			filter + "</e:CreatePullPointSubscription></s:Body></s:Envelope>");
	boost::property_tree::ptree request;
	boost::property_tree::read_xml(xml, request);
	return ParsePullPointTopicFilter(request, {{"srv", "urn:topics"}, {"other", "urn:other"}},
			{"srv:Root", "srv:Root/Child", "srv:Root/other:Extension/Leaf", "srv:Rooted/Child", "other:Root/Child"});
}

std::string Filter(const std::string& expression, const std::string& dialect, const std::string& attributes = "")
{
	return "<e:Filter><n:TopicExpression Dialect='" + dialect + "' " + attributes + ">" + expression +
			"</n:TopicExpression></e:Filter>";
}
} // namespace

BOOST_AUTO_TEST_CASE(PullPointTopicFilterMatchesNamespaceAndPath)
{
	BOOST_TEST(!ParseFilter(""));
	BOOST_TEST(!ParseFilter("<e:Filter/>"));
	auto exact = ParseFilter(Filter("a:Root/Child", ConcreteTopicDialect));
	BOOST_TEST(exact("srv:Root/Child"));
	BOOST_TEST(!exact("srv:Root"));
	BOOST_TEST(!exact("other:Root/Child"));
	auto subtree = ParseFilter(Filter(" t:Root//. | t:Missing ", ConcreteSetTopicDialect, "xmlns:t='urn:topics'"));
	BOOST_TEST(subtree("srv:Root"));
	BOOST_TEST(subtree("srv:Root/Child"));
	BOOST_TEST(subtree("srv:Root/other:Extension/Leaf"));
	BOOST_TEST(!subtree("srv:Rooted/Child"));
	BOOST_TEST(!subtree("other:Root/Child"));
	auto alternatives = ParseFilter(Filter("a:Root | b:Root/Child", ConcreteSetTopicDialect, "xmlns:b='urn:other'"));
	BOOST_TEST(alternatives("srv:Root"));
	BOOST_TEST(alternatives("other:Root/Child"));
	BOOST_TEST(!alternatives("srv:Root/Child"));
	auto extension = ParseFilter(Filter("a:Root/b:Extension/Leaf", ConcreteTopicDialect, "xmlns:b='urn:other'"));
	BOOST_TEST(extension("srv:Root/other:Extension/Leaf"));
	auto intersection = ParseFilter(
			std::string("<e:Filter><n:TopicExpression Dialect='") + ConcreteSetTopicDialect +
			"'>a:Root//.</n:TopicExpression><n:TopicExpression Dialect='" + ConcreteTopicDialect +
			"' xmlns='urn:topics'>Root/Child</n:TopicExpression></e:Filter>");
	BOOST_TEST(intersection("srv:Root/Child"));
	BOOST_TEST(!intersection("srv:Root"));
	BOOST_TEST(!intersection("other:Root/Child"));
}

BOOST_AUTO_TEST_CASE(PullPointTopicFilterDistinguishesSyntaxAndSupport)
{
	auto fault = [](const std::string& element) {
		return [element](const SubscriptionFault& error) { return error.element == "wsnt:" + element; };
	};
	for (const auto* invalid : {"", "a:Root/", "a:Root//Child", "a:Root||a:Root", "a:Root| ",
			"unknown:Root", "a:1Root", "a:Root/Child Name", "a:Root/a::Child"})
		BOOST_CHECK_EXCEPTION(ParseFilter(Filter(invalid, ConcreteSetTopicDialect)), SubscriptionFault,
				fault("InvalidTopicExpressionFault"));
	for (const auto* invalid : {"a:Root//.", "a:Root|a:Root/Child"})
		BOOST_CHECK_EXCEPTION(ParseFilter(Filter(invalid, ConcreteTopicDialect)), SubscriptionFault,
				fault("InvalidTopicExpressionFault"));
	for (const auto* unsupported : {"t:Root/Child", "a:Root/Missing", "a:Missing//."})
		BOOST_CHECK_EXCEPTION(ParseFilter(Filter(unsupported, ConcreteSetTopicDialect)), SubscriptionFault,
				fault("TopicNotSupportedFault"));
}

BOOST_AUTO_TEST_CASE(ItemFilterEvaluatesSerializedMessageItems)
{
	using osrv::event::NotificationMessage;
	using osrv::event::ParseItemFilter;
	NotificationMessage event;
	event.source_item_descriptions = {{"InputToken", "input 0"}};
	event.key_simple_items = {{"Track", "1"}};
	event.data_name = "LogicalState";
	event.data_value = "true";
	event.data_simple_items = {{"Other", "false"}};
	boost::property_tree::ptree element;
	element.put("<xmlattr>.Name", "Information");
	event.data_element_items.push_back(element);
	const std::map<std::string, std::string> namespaces{
			{"t", "http://www.onvif.org/ver10/schema"}, {"wrong", "urn:wrong"}};
	auto matches = [&](std::string_view expression) { return ParseItemFilter(expression, namespaces)(event); };
	BOOST_TEST(matches("boolean(//t:SimpleItem[@Name='InputToken' and @Value='input 0'])"));
	BOOST_TEST(matches("boolean(//t:SimpleItem[@Name='Track' and @Value='1'])"));
	BOOST_TEST(matches("boolean(//t:ElementItem[@Name='Information' and not(@Value='')])"));
	BOOST_TEST(!matches("boolean(//t:SimpleItem[@Name='LogicalState' and @Value='false'])"));
	BOOST_TEST(!matches("boolean(//t:SimpleItem[@Name='Information'])"));
	BOOST_TEST(matches("boolean(//SimpleItem[@Name='InputToken']) or "
			"boolean(//SimpleItem[@Name='missing']) and boolean(//SimpleItem[@Name='Other'])"));
	BOOST_TEST(!matches("(boolean(//SimpleItem[@Name='InputToken']) or "
			"boolean(//SimpleItem[@Name='missing'])) and not(boolean(//SimpleItem[@Name='Other']))"));
	for (const auto* bad : {"", "true()", "boolean(//wrong:SimpleItem[@Name='InputToken'])",
			"boolean(//t:SimpleItem[@Unknown='InputToken'])", "boolean(//SimpleItem[@Name='a']) or"})
		BOOST_CHECK_THROW(ParseItemFilter(bad, namespaces), std::invalid_argument);
}
