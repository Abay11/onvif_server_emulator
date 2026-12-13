#!/usr/bin/env python3
"""Check independent PullPoint delivery against a running default emulator."""
import argparse
import http.client
import uuid
from urllib.parse import urlsplit
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape, quoteattr

S = "http://www.w3.org/2003/05/soap-envelope"
E = "http://www.onvif.org/ver10/events/wsdl"
W = "http://docs.oasis-open.org/wsn/b-2"
A = "http://www.w3.org/2005/08/addressing"
T = "http://www.onvif.org/ver10/schema"
TOPICS = "http://www.onvif.org/ver10/topics"
CONCRETE = "http://docs.oasis-open.org/wsn/t-1/TopicExpression/Concrete"
CONCRETE_SET = "http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet"
ITEM_FILTER = "http://www.onvif.org/ver10/tev/messageContentFilter/ItemFilter"


def call(url, operation, body="", expected=200, *, parse=ET.fromstring):
    namespace = W if operation in ("Renew", "Unsubscribe") else E
    if operation in ("Renew", "Unsubscribe"):
        action = f"http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/{operation}Request"
    elif operation in ("CreatePullPointSubscription", "GetEventProperties"):
        action = f"{E}/EventPortType/{operation}Request"
    else:
        action = f"{E}/PullPointSubscription/{operation}Request"
    if operation == "Renew" and not body:
        body = "<n:TerminationTime>PT60S</n:TerminationTime>"
    payload = (f'<s:Envelope xmlns:s="{S}" xmlns:wsa="{A}" xmlns:e="{E}" xmlns:n="{namespace}">'
               f'<s:Header><wsa:To>{url}</wsa:To><wsa:Action>{action}</wsa:Action>'
               f'<wsa:MessageID>urn:uuid:{uuid.uuid4()}</wsa:MessageID></s:Header>'
               f'<s:Body><n:{operation}>{body}</n:{operation}></s:Body></s:Envelope>')
    endpoint = urlsplit(url)
    connection = http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=70)
    try:
        connection.request("POST", endpoint.path, payload, {"Content-Type": "application/soap+xml"})
        response = connection.getresponse()
        data = response.read()
        assert response.status == expected, (operation, response.status, data)
        return parse(data)
    finally:
        connection.close()


def pull(url, limit=1024, timeout="PT1S"):
    root = call(url, "PullMessages", f"<e:Timeout>{timeout}</e:Timeout><e:MessageLimit>{limit}</e:MessageLimit>")
    return root.findall(f".//{{{W}}}NotificationMessage")


def topic_filter(expression, dialect=CONCRETE, namespace=TOPICS):
    return (f'<e:Filter xmlns:w="{W}"><w:TopicExpression xmlns:topic={quoteattr(namespace)} '
            f'Dialect={quoteattr(dialect)}>{escape(expression)}</w:TopicExpression></e:Filter>')


def check_filter_dialects(properties):
    assert [element.text for element in properties.findall(f"{{{W}}}TopicExpressionDialect")] == [
        CONCRETE, CONCRETE_SET]
    dialect, = properties.findall(f"{{{E}}}MessageContentFilterDialect")
    assert dialect.text == ITEM_FILTER


def check_filter_faults(endpoint, *, schema=None):
    if schema is not None:
        from lxml import etree

        def parse(xml):
            envelope = etree.fromstring(xml)
            schema.assertValid(envelope)
            for detail in envelope.findall(f".//{{{S}}}Detail/*"):
                schema.assertValid(detail)
            return envelope
    else:
        parse = ET.fromstring

    def allocate():
        subscribed = call(endpoint, "CreatePullPointSubscription")
        url = subscribed.findtext(f".//{{{A}}}Address")
        call(url, "Unsubscribe")
        return int(urlsplit(url).path.rsplit("/s", 1)[1])

    before = allocate()
    for fault_name, body in (
            ("InvalidTopicExpressionFault", topic_filter("topic:Device//.")),
            ("TopicExpressionDialectUnknownFault", topic_filter("topic:Device", "urn:unknown")),
            ("TopicNotSupportedFault", topic_filter("topic:Device/Trigger/DigitalInput", namespace="urn:wrong")),
            ("InvalidMessageContentExpressionFault", f'<e:Filter xmlns:w="{W}"><w:MessageContent '
                                                     f'Dialect="{ITEM_FILTER}">boolean(//SimpleItem[</w:MessageContent>'
                                                     '</e:Filter>'),
            ("InvalidFilterFault", f'<e:Filter xmlns:w="{W}"><w:MessageContent Dialect="urn:unknown">'
                                   'true()</w:MessageContent></e:Filter>')):
        envelope = call(endpoint, "CreatePullPointSubscription", body, expected=500, parse=parse)
        assert envelope.findtext(f"{{{S}}}Header/{{{A}}}Action") == f"{A}/soap/fault"
        fault, = envelope.find(f"{{{S}}}Body")
        assert fault.tag == f"{{{S}}}Fault"
        assert fault.findtext(f"{{{S}}}Code/{{{S}}}Value") == "s:Receiver"
        detail, = fault.find(f"{{{S}}}Detail")
        assert detail.tag == f"{{{W}}}{fault_name}"
        assert detail.findtext("{http://docs.oasis-open.org/wsrf/bf-2}Timestamp")
        if fault_name == "InvalidFilterFault":
            unknown, = detail.findall(f"{{{W}}}UnknownFilter")
            prefix, local = unknown.text.split(":")
            assert local == "MessageContent"
            if schema is not None:
                assert unknown.nsmap[prefix] == W
        assert envelope.find(f".//{{{E}}}SubscriptionReference") is None
    assert allocate() == before + 1, "A rejected filter allocated a subscription"
    print("PASS typed filter faults and no subscription allocation on rejection")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--http-port", type=int, default=8080)
    args = parser.parse_args()
    endpoint = f"http://{args.host}:{args.http_port}/onvif/event_service"
    check_filter_dialects(call(endpoint, "GetEventProperties").find(f".//{{{E}}}GetEventPropertiesResponse"))
    check_filter_faults(endpoint)
    subscriptions = []
    try:
        for _ in range(2):
            root = call(endpoint, "CreatePullPointSubscription")
            subscriptions.append(root.find(f".//{{{A}}}Address").text)
        first, second = subscriptions
        assert first != second, subscriptions
        for url in subscriptions:
            messages = pull(url, 1)
            assert len(messages) == 1, messages
            assert messages[0].find(f".//{{{T}}}Message").get("PropertyOperation") == "Initialized"
        seen = [set(), set()]
        for _ in range(4):
            for index, url in enumerate(subscriptions):
                # Default generators can take 30 seconds to publish a change.
                for message in pull(url, timeout="PT35S"):
                    if message.find(f".//{{{T}}}Message").get("PropertyOperation") != "Initialized":
                        seen[index].add(ET.tostring(message))
            if seen[0] & seen[1]:
                break
        assert seen[0] & seen[1], "Subscribers did not receive an identical live notification"
        call(first, "SetSynchronizationPoint")
        assert any(message.find(f".//{{{T}}}Message").get("PropertyOperation") == "Initialized"
                   for message in pull(first))
        call(first, "Unsubscribe")
        subscriptions.remove(first)
        unknown = call(first, "Renew", expected=500)
        assert unknown.find(".//{http://docs.oasis-open.org/wsrf/r-2}ResourceUnknownFault") is not None
        call(second, "Renew")
        assert pull(second, timeout="PT35S"), "Second subscription stopped when the first unsubscribed"
        print("PASS two unique PullPoints, initial state, MessageLimit, identical live events, "
              "synchronization, independent unsubscribe and ResourceUnknown fault")
    finally:
        for url in subscriptions:
            call(url, "Unsubscribe")


if __name__ == "__main__":
    main()
