#!/usr/bin/env python3
"""Exercise Events SOAP contracts against a source-built emulator with copied settings."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from datetime import datetime, timedelta, timezone
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import queue
from pathlib import Path
import socket
import ssl
import threading
import time
from urllib.parse import urlsplit
import uuid
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape, quoteattr

from event_delivery_smoke import A, S, E, T, W, TOPICS, CONCRETE_SET, ITEM_FILTER

DEVICE = "http://www.onvif.org/ver10/device/wsdl"
TOPIC_SET = "http://docs.oasis-open.org/wsn/t-1"
RESOURCE = "http://docs.oasis-open.org/wsrf/r-2"
EVENT_ACTIONS = f"{E}/EventPortType/"
PULL_ACTIONS = f"{E}/PullPointSubscription/"
PRODUCER = "http://docs.oasis-open.org/wsn/bw-2/NotificationProducer/"
MANAGER = "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/"
NOTIFY = "http://docs.oasis-open.org/wsn/bw-2/NotificationConsumer/Notify"


class Soap:
    def __init__(self, artifacts):
        self.artifacts = artifacts

    def send(self, url, body, *, action="", variant=0, status=200, record=None):
        msg_id = f"urn:uuid:{uuid.uuid4()}"
        if variant == 4:
            header = (f'<s:Header><s:To xmlns:s="{A}">{escape(url)}</s:To>'
                      f'<s:Action xmlns:s="{A}">{action}</s:Action>'
                      f'<s:MessageID xmlns:s="{A}">{msg_id}</s:MessageID></s:Header>')
        elif variant == 3:
            header = (f'<s:Header xmlns:h="{A}"><a:To>{escape(url)}</a:To>'
                      f'<h:Action>{action}</h:Action><h:MessageID>{msg_id}</h:MessageID></s:Header>')
        else:
            header = (f'<s:Header><a:To>{escape(url)}</a:To><a:Action>{action}</a:Action>'
                      f'<a:MessageID>{msg_id}</a:MessageID></s:Header>')
        document = (f'<s:Envelope xmlns:s="{S}" xmlns:a="{A}" xmlns:e="{E}" xmlns:n="{W}">'
                    f'{header if action else ""}<s:Body>{body}</s:Body></s:Envelope>')
        endpoint = urlsplit(url)
        if endpoint.scheme == "https":
            conn = http.client.HTTPSConnection(endpoint.hostname, endpoint.port,
                                               context=ssl._create_unverified_context(), timeout=12)
        else:
            conn = http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=12)
        try:
            conn.request("POST", endpoint.path, document, {"Content-Type": "application/soap+xml"})
            response = conn.getresponse()
            data = response.read()
            assert response.status == status, (body, response.status, data)
            assert response.getheader("Content-Type").startswith("application/soap+xml")
        finally:
            conn.close()
        if record and self.artifacts:
            (self.artifacts / (record + ".xml")).write_bytes(data)
        return ET.fromstring(data)

    def event(self, url, name, arguments="", *, prefix="e", **kwargs):
        if prefix == "n":
            action = MANAGER
        elif urlsplit(url).path.endswith("/event_service"):
            action = EVENT_ACTIONS
        else:
            action = PULL_ACTIONS
        return self.send(url, f"<{prefix}:{name}>{arguments}</{prefix}:{name}>",
                         action=f"{action}{name}Request", **kwargs)

    def pull(self, url, duration="PT0S", limit=20):
        result = self.event(url, "PullMessages", f"<e:Timeout>{duration}</e:Timeout><e:MessageLimit>{limit}</e:MessageLimit>")
        return result.findall(f".//{{{W}}}NotificationMessage")

    def unsubscribe(self, url, **kwargs):
        return self.event(url, "Unsubscribe", prefix="n", **kwargs)


def typed_fault(envelope, fault, namespace=W):
    assert envelope.findtext(f".//{{{A}}}Action") == A + "/soap/fault"
    assert envelope.findtext(f".//{{{S}}}Code/{{{S}}}Value") == "s:Receiver"
    detail, = envelope.find(f".//{{{S}}}Detail")
    assert detail.tag == f"{{{namespace}}}{fault}"
    return detail


def reference(response):
    return response.findtext(f".//{{{A}}}Address")


def times(response):
    def parse(name):
        text = response.findtext(f".//{{{W}}}{name}")
        assert text.endswith("Z"), text
        return datetime.fromisoformat(text)
    return parse("CurrentTime"), parse("TerminationTime")


def content_filter(expression):
    return f'<n:MessageContent xmlns:t="{T}" Dialect="{ITEM_FILTER}">{escape(expression)}</n:MessageContent>'


def topic_filter(expression):
    return (f'<n:TopicExpression xmlns:dev="{TOPICS}" Dialect="{CONCRETE_SET}">'
            f'{escape(expression)}</n:TopicExpression>')


def topics(messages):
    return {msg.findtext(f"{{{W}}}Topic").split(":", 1)[-1] for msg in messages}


def capabilities(soap, endpoint, expected_producer):
    device = endpoint.rsplit("/", 1)[0] + "/device_service"
    direct = soap.send(endpoint, f'<GetServiceCapabilities xmlns="{E}"/>',
                       action=EVENT_ACTIONS + "GetServiceCapabilitiesRequest", record="event-capabilities")
    assert direct.findtext(f".//{{{A}}}Action") == EVENT_ACTIONS + "GetServiceCapabilitiesResponse"
    assert direct.findtext(f".//{{{A}}}RelatesTo").startswith("urn:uuid:")
    cap = direct.find(f".//{{{E}}}Capabilities").attrib
    assert int(cap["MaxNotificationProducers"]) == expected_producer
    assert int(cap["MaxPullPoints"]) == 32
    soap.send(endpoint, '<GetServiceCapabilities xmlns="urn:unrelated"/>',
              action=EVENT_ACTIONS + "GetServiceCapabilitiesRequest", status=400)
    soap.send(endpoint, "<e:GetServiceCapabilities/>", action=EVENT_ACTIONS + "GetEventPropertiesRequest", status=400)

    for include in ("true", "false"):
        embedded = soap.send(device, f'<GetServices xmlns="{DEVICE}"><IncludeCapability>{include}</IncludeCapability></GetServices>',
                             record="device-event-services" if include == "true" else None)
        entry, = [item for item in embedded.findall(f".//{{{DEVICE}}}Service")
                  if item.findtext(f"{{{DEVICE}}}Namespace") == E]
        assert entry.findtext(f"{{{DEVICE}}}XAddr") == endpoint
        result = entry.find(f"{{{DEVICE}}}Capabilities/{{{E}}}Capabilities")
        if include == "true":
            assert result.attrib == cap
        else:
            assert entry.find(f"{{{DEVICE}}}Capabilities") is None
    legacy = soap.send(device, f'<GetCapabilities xmlns="{DEVICE}"><Category>All</Category></GetCapabilities>')
    events = legacy.find(f".//{{{T}}}Events")
    assert events.find(f"{{{T}}}WSPullPointSupport") is not None
    print("PASS EVENT-3-1-37, EVENT-5-1-1, EVENT-5-1-2 capability discovery")
    return int(cap["MaxPullPoints"])


def pullpoint_checks(soap, endpoint, capacity):
    def create(arguments="", **kwargs):
        return soap.event(endpoint, "CreatePullPointSubscription", arguments, **kwargs)

    urls = []
    try:
        # Keep the short lease in the last slot so independent expiry releases capacity.
        for _ in range(capacity - 1):
            urls.append(reference(create()))
        last = reference(create("<e:InitialTerminationTime>PT1.5S</e:InitialTerminationTime>"))
        assert len(set(urls + [last])) == capacity
        typed_fault(create(status=500, record="capacity-fault"), "SubscribeCreationFailedFault")
        for _ in range(20):
            time.sleep(.1)
            reply = soap.event(last, "Renew", "<n:TerminationTime>PT0S</n:TerminationTime>", prefix="n", status=500)
            if reply.find(f".//{{{RESOURCE}}}ResourceUnknownFault") is not None:
                break
        else:
            raise AssertionError("Short PullPoint did not expire")
        replacement = reference(create())
        soap.unsubscribe(replacement)
        typed_fault(soap.unsubscribe(replacement, status=500, record="unsubscribe-fault"), "ResourceUnknownFault", RESOURCE)
        replacement = reference(create())
        soap.unsubscribe(replacement)
    finally:
        for url in urls:
            soap.unsubscribe(url)

    response = create("<e:InitialTerminationTime>PT20S</e:InitialTerminationTime>", record="pullpoint-create")
    url = reference(response)
    current, deadline = times(response)
    assert deadline - current == timedelta(seconds=20)
    try:
        fault = typed_fault(soap.event(url, "Renew", "<n:TerminationTime>PT0S</n:TerminationTime>",
                                       prefix="n", status=500, record="renew-time-fault"),
                            "UnacceptableTerminationTimeFault")
        assert fault.findtext(f"{{{W}}}MinimumTime").endswith("Z")
        now = datetime.now(timezone.utc)
        future = (now + timedelta(minutes=5)).isoformat().replace("+00:00", "Z")
        renewed = soap.event(url, "Renew", f"<n:TerminationTime>{future}</n:TerminationTime>",
                             prefix="n", record="pullpoint-renew")
        assert times(renewed)[1] == datetime.fromisoformat(future)
        pulled = soap.event(url, "PullMessages", "<e:Timeout>PT0S</e:Timeout><e:MessageLimit>1</e:MessageLimit>",
                            record="pullpoint-messages")
        assert datetime.fromisoformat(pulled.findtext(f".//{{{E}}}TerminationTime")) == datetime.fromisoformat(future)
        invalid_timeout = soap.event(url, "PullMessages", "<e:Timeout>PT61S</e:Timeout><e:MessageLimit>1</e:MessageLimit>",
                                     status=400, record="pullpoint-limit-fault")
        assert invalid_timeout.findtext(f".//{{{A}}}Action") == PULL_ACTIONS + "PullMessages/Fault/PullMessagesFaultResponse"
        assert invalid_timeout.findtext(f".//{{{E}}}MaxTimeout") == "PT60S"
        assert int(invalid_timeout.findtext(f".//{{{E}}}MaxMessageLimit")) > 0
    finally:
        soap.unsubscribe(url)

    invalid = create("<e:InitialTerminationTime>broken</e:InitialTerminationTime>",
                     status=500, record="creation-time-fault")
    typed_fault(invalid, "UnacceptableInitialTerminationTimeFault")
    create('<InitialTerminationTime xmlns="urn:wrong">PT10S</InitialTerminationTime>', status=400)
    empty_match = content_filter("boolean(//SimpleItem[@Name='MissingField'])")
    url = reference(create(f"<e:Filter>{empty_match}</e:Filter><e:InitialTerminationTime>PT0.5S</e:InitialTerminationTime>"))
    assert not soap.pull(url, "PT1S")
    assert not soap.pull(url)
    with ThreadPoolExecutor() as executor:
        future = executor.submit(soap.event, url, "PullMessages",
                                 "<e:Timeout>PT5S</e:Timeout><e:MessageLimit>1</e:MessageLimit>",
                                 status=500, record="pending-pull-fault")
        time.sleep(.15)
        soap.unsubscribe(url)
        typed_fault(future.result(timeout=3), "ResourceUnknownFault", RESOURCE)
    print("PASS EVENT-3-1-19, EVENT-3-1-20 and EVENT-3-1-37 lifecycle, capacity and pending pull")


def filter_checks(soap, endpoint):
    report = soap.event(endpoint, "GetEventProperties", record="event-properties")
    dialect, = report.findall(f".//{{{E}}}MessageContentFilterDialect")
    assert dialect.text == ITEM_FILTER
    topic_set = report.find(f".//{{{TOPIC_SET}}}TopicSet")
    device = topic_set.find(f"{{{TOPICS}}}Device")
    trigger, = [node for node in device if node.tag.rsplit("}", 1)[-1] == "Trigger"]
    discovered = {tag.tag.rsplit("}", 1)[-1] for tag in trigger if tag.get(f"{{{TOPIC_SET}}}topic") in ("true", "1")}
    assert {"DigitalInput", "Relay"} <= discovered, discovered
    digital, relay = ("Device/Trigger/" + name for name in ("DigitalInput", "Relay"))
    for expression, expected in ((f"dev:{digital}", {digital}),
                                  (f"dev:{relay}|dev:{digital}", {relay, digital}),
                                  ("dev:Device/Trigger//.", {relay, digital}),
                                  ("dev:Device/Trigger//.|dev:Unknown", {relay, digital})):
        selected = reference(soap.event(endpoint, "CreatePullPointSubscription", f"<e:Filter>{topic_filter(expression)}</e:Filter>"))
        try:
            assert topics(soap.pull(selected)) == expected
            soap.event(selected, "SetSynchronizationPoint")
            assert topics(soap.pull(selected)) == expected
        finally:
            soap.unsubscribe(selected)
    for malformed in ("", "|"):
        typed_fault(soap.event(endpoint, "CreatePullPointSubscription",
                               f"<e:Filter>{topic_filter(malformed)}</e:Filter>", status=500),
                    "InvalidTopicExpressionFault")
    fault = soap.event(endpoint, "CreatePullPointSubscription",
                       "<e:Filter>" + content_filter("boolean(//t:SimpleItem[") + "</e:Filter>", status=500,
                       record="item-filter-fault")
    typed_fault(fault, "InvalidMessageContentExpressionFault")
    selected = reference(soap.event(endpoint, "CreatePullPointSubscription",
                                    "<e:Filter>" + topic_filter("dev:Device/Trigger//.") +
                                    content_filter("boolean(//t:SimpleItem[@Name='RelayToken'])") + "</e:Filter>"))
    try:
        assert topics(soap.pull(selected)) == {relay}
        soap.event(selected, "SetSynchronizationPoint")
        assert topics(soap.pull(selected, limit=1)) == {relay}
        assert topics(soap.pull(selected)) <= {relay}
    finally:
        soap.unsubscribe(selected)
    print("PASS EVENT-1-1-2, EVENT-3-1-16, EVENT-3-1-25, EVENT-3-1-33–35 and regression checks 3-1-17/38")


@contextmanager
def consumer(origin, artifacts, certificate, key):
    received = queue.Queue()
    stalled = threading.Event()
    release = threading.Event()

    class Listener(ThreadingHTTPServer):
        address_family = socket.AF_INET6 if ":" in origin.hostname else socket.AF_INET

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            data = self.rfile.read(int(self.headers["Content-Length"]))
            if self.path == "/stall":
                stalled.set()
                release.wait(timeout=10)
                return
            assert self.headers["Content-Type"].startswith("application/soap+xml")
            received.put((self.path, ET.fromstring(data)))
            if artifacts:
                (artifacts / "notify.xml").write_bytes(data)
            self.send_response(202)
            self.send_header("Content-Length", "0")
            self.end_headers()

        def log_message(self, *_):
            pass

    with Listener((origin.hostname, origin.port), Handler) as listener:
        if origin.scheme == "https":
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(certificate, key)
            listener.socket = context.wrap_socket(listener.socket, server_side=True)
        worker = threading.Thread(target=listener.serve_forever)
        worker.start()
        try:
            yield received, stalled
        finally:
            release.set()
            listener.shutdown()
            worker.join()


def push_checks(soap, endpoint, origin, certificate, key):
    def subscribe(address, variant=0, *, status=200, lifetime="PT8S"):
        address = escape(address)
        timing = f"<n:InitialTerminationTime>{lifetime}</n:InitialTerminationTime>"
        filt = "<n:Filter>" + topic_filter("dev:Device/Trigger//.|dev:Unknown") + content_filter(
            "boolean(//t:SimpleItem[@Name='RelayToken'])") + "</n:Filter>"
        variants = [
            f'<n:Subscribe xmlns:n="{W}"><ConsumerReference xmlns="{W}">'
            f'<Address xmlns="{A}">{address}</Address></ConsumerReference>{filt}{timing}</n:Subscribe>',
            f'<Subscribe xmlns="{W}"><ConsumerReference><a:Address>{address}</a:Address>'
            f'</ConsumerReference>{filt}{timing}</Subscribe>',
            f'<alt:Subscribe xmlns:alt="{W}" xmlns:q="{A}"><alt:ConsumerReference><q:Address>{address}</q:Address>'
            f'</alt:ConsumerReference>{filt}{timing}</alt:Subscribe>',
            f'<n:Subscribe xmlns:b="{W}"><b:ConsumerReference><a:Address>{address}</a:Address>'
            f'</b:ConsumerReference>{filt}{timing}</n:Subscribe>',
            f'<a:Subscribe xmlns:a="{W}"><a:ConsumerReference><a:Address xmlns:a="{A}">{address}</a:Address>'
            f'</a:ConsumerReference>{filt}{timing}</a:Subscribe>',
        ]
        return soap.send(endpoint, variants[variant], action=PRODUCER + "SubscribeRequest", variant=variant,
                         status=status, record="push-subscribe" if status == 200 else "push-subscribe-fault")

    if origin is None:
        typed_fault(subscribe("http://127.0.0.1:19081/disabled", status=500), "SubscribeCreationFailedFault")
        print("PASS disabled Basic Notification rejected with a typed fault")
        return

    typed_fault(subscribe("http://fe80::123a:c497:c7a3:53a6%7/onvif_notify_server", status=500), "SubscribeCreationFailedFault")
    typed_fault(subscribe("http://127.0.0.1:1/disallowed", status=500), "SubscribeCreationFailedFault")
    soap.send(endpoint, f'<Subscribe xmlns="urn:wrong"><ConsumerReference xmlns="{W}"/>'
              '</Subscribe>', action=PRODUCER + "SubscribeRequest", status=400)
    typed_fault(soap.send(endpoint, f'<n:GetCurrentMessage><n:Topic xmlns:dev="{TOPICS}" Dialect="{CONCRETE_SET}">'
                          'dev:Device/Trigger/Relay</n:Topic></n:GetCurrentMessage>',
                          action=PRODUCER + "GetCurrentMessageRequest", status=500),
                "NoCurrentMessageOnTopicFault")

    with consumer(urlsplit(origin), soap.artifacts, certificate, key) as (received, stalled):
        slow = reference(subscribe(origin + "/stall"))
        assert stalled.wait(timeout=3)
        pullpoint = reference(soap.event(endpoint, "CreatePullPointSubscription"))
        try:
            assert soap.pull(pullpoint)
        finally:
            soap.unsubscribe(pullpoint)
        soap.unsubscribe(slow)

        device = endpoint.rsplit("/", 1)[0] + "/device_service"
        relays = soap.send(device, f'<GetRelayOutputs xmlns="{DEVICE}"/>')
        relay_tokens = {relay.get("token") for relay in relays.findall(f".//{{{DEVICE}}}RelayOutputs")}
        assert relay_tokens
        token = sorted(relay_tokens)[0]

        def initialized(path):
            pending = relay_tokens.copy()
            while pending:
                target, envelope = received.get(timeout=3)
                assert target == path, (target, path)
                assert envelope.findtext(f".//{{{A}}}Action") == NOTIFY
                messages = envelope.findall(f".//{{{W}}}NotificationMessage")
                assert topics(messages) == {"Device/Trigger/Relay"}
                for message in messages:
                    state = message.find(f".//{{{T}}}Message")
                    assert state.get("PropertyOperation") == "Initialized"
                    item, = state.findall(f"{{{T}}}Source/{{{T}}}SimpleItem")
                    assert item.get("Name") == "RelayToken"
                    pending.remove(item.get("Value"))

        def relay(active):
            body = (f'<SetRelayOutputState xmlns="{DEVICE}"><RelayOutputToken>{escape(token)}</RelayOutputToken>'
                    f'<LogicalState>{"active" if active else "inactive"}</LogicalState></SetRelayOutputState>')
            soap.send(device, body)

        relay(False)
        for variant in range(5):
            path = f"/namespace-{variant}"
            response = subscribe(origin + path, variant)
            url = reference(response)
            current, deadline = times(response)
            assert deadline - current == timedelta(seconds=8)
            try:
                for sync in (False, True):
                    if sync:
                        soap.event(url, "SetSynchronizationPoint")
                    initialized(path)
                if variant == 0:
                    relay(True)
                    target, envelope = received.get(timeout=3)
                    assert target == path
                    changed = envelope.find(f".//{{{T}}}Message")
                    assert changed.get("PropertyOperation") == "Changed"
                    assert any(node.get("Name") == "LogicalState" and node.get("Value") == "active"
                               for node in changed.findall(f".//{{{T}}}SimpleItem"))
                renewed = soap.event(url, "Renew", "<n:TerminationTime>PT10S</n:TerminationTime>", prefix="n")
                current, deadline = times(renewed)
                assert deadline - current == timedelta(seconds=10)
            finally:
                soap.unsubscribe(url)
            typed_fault(soap.unsubscribe(url, status=500), "ResourceUnknownFault", RESOURCE)
        short = reference(subscribe(origin + "/short", lifetime="PT0.8S"))
        initialized("/short")
        time.sleep(1)
        relay(False)
        typed_fault(soap.unsubscribe(short, status=500), "ResourceUnknownFault", RESOURCE)
        try:
            target, _ = received.get(timeout=.25)
            raise AssertionError(f"Unexpected delivery after unsubscribe or expiry: {target}")
        except queue.Empty:
            pass
    print("PASS EVENT-4-1-6–10 and Basic Notification lifecycle over configured callback")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", default="http://127.0.0.1:8080/onvif/event_service")
    parser.add_argument("--callback-origin", help="Allowed HTTP(S) test consumer origin, including its port")
    parser.add_argument("--callback-cert", type=Path)
    parser.add_argument("--callback-key", type=Path)
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    if args.artifacts:
        args.artifacts.mkdir(parents=True, exist_ok=True)
    soap = Soap(args.artifacts)
    limit = capabilities(soap, args.endpoint, int(bool(args.callback_origin)))
    pullpoint_checks(soap, args.endpoint, limit)
    filter_checks(soap, args.endpoint)
    push_checks(soap, args.endpoint, args.callback_origin, args.callback_cert, args.callback_key)


if __name__ == "__main__":
    main()
