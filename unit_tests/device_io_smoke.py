#!/usr/bin/env python3
"""Check DeviceIO SOAP and PullPoint against a server with one bistable relay and two linked inputs."""
import argparse
from contextlib import ExitStack
import http.client
import json
import shutil
import subprocess
import tempfile
import time
from pathlib import Path
import sys
import xml.etree.ElementTree as ET
from urllib.request import Request
from xml.sax.saxutils import escape, quoteattr

from event_delivery_smoke import A, S, T, TOPICS, W, call, pull, topic_filter, CONCRETE_SET

DEVICE = "http://www.onvif.org/ver10/device/wsdl"
IO = "http://www.onvif.org/ver10/deviceIO/wsdl"
IO_ACTION = "http://www.onvif.org/ver10/deviceio/wsdl"
INPUT_OPTIONS = "GetDigitalInputConfigurationOptions"
SET_INPUTS = "SetDigitalInputConfigurations"
INPUT_TOPIC = "tns1:Device/Trigger/DigitalInput"
RELAY_TOPIC = "tns1:Device/Trigger/Relay"


def soap(host, port, operation, parameters="", *, io=True, device_body=False, status=200, schemas=None):
    wrapper = DEVICE if not io or device_body else IO
    action = IO_ACTION if io else DEVICE
    route = "deviceio_service" if io else "device_service"
    request = (f'<s:Envelope xmlns:s="{S}" xmlns:q="{wrapper}" xmlns:tt="{T}">'
               f'<s:Body><q:{operation}>{parameters}</q:{operation}></s:Body></s:Envelope>')
    if schemas and operation in (INPUT_OPTIONS, "GetDigitalInputs", SET_INPUTS):
        from lxml import etree

        request_body, = etree.fromstring(request.encode()).find(f"{{{S}}}Body")
        schemas[IO].validate(request_body)
    connection = http.client.HTTPConnection(host, port, timeout=10)
    try:
        connection.request("POST", f"/onvif/{route}", request, {
            "Content-Type": f'application/soap+xml; action="{action}/{operation}"'
        })
        response = connection.getresponse()
        payload = response.read()
        assert response.status == status, (operation, response.status, payload)
    finally:
        connection.close()
    if schemas:
        from lxml import etree

        envelope = etree.fromstring(payload)
        if status != 200:
            schemas[S].assertValid(envelope)
        else:
            body, = envelope.find(f"{{{S}}}Body")
            schemas[wrapper].validate(body)
    envelope = ET.fromstring(payload)
    body, = envelope.find(f"{{{S}}}Body")
    return body


def inventory(host, port, *, schemas=None):
    inputs = soap(host, port, "GetDigitalInputs", schemas=schemas)
    relays = soap(host, port, "GetRelayOutputs", device_body=True, schemas=schemas)
    assert ET.tostring(relays) == ET.tostring(soap(host, port, "GetRelayOutputs", io=False, schemas=schemas))
    return ([element.attrib["token"] for element in inputs], [element.attrib["token"] for element in relays])


def relay_settings(host, port, token, *, schemas=None):
    relays = soap(host, port, "GetRelayOutputs", device_body=True, schemas=schemas)
    assert ET.tostring(relays) == ET.tostring(soap(host, port, "GetRelayOutputs", io=False, schemas=schemas))
    relay, = [entry for entry in relays if entry.get("token") == token]
    return tuple(relay.findtext(f"{{{T}}}Properties/{{{T}}}{field}") for field in ("Mode", "DelayTime", "IdleState"))


def set_relay(host, port, token, active, io=True, *, schemas=None, status=200):
    parameters = (f"<q:RelayOutputToken>{escape(token)}</q:RelayOutputToken>"
                  f"<q:LogicalState>{'active' if active else 'inactive'}</q:LogicalState>")
    return soap(host, port, "SetRelayOutputState", parameters, io=io, device_body=True, schemas=schemas, status=status)


def input_idle_states(host, port, schemas):
    response = soap(host, port, "GetDigitalInputs", schemas=schemas)
    return {element.attrib["token"]: element.attrib["IdleState"] for element in response}


def set_input_idle_states(host, port, settings, schemas, status=200):
    arguments = []
    for token, state in settings:
        idle = f" IdleState={quoteattr(state)}" if state is not None else ""
        arguments.append(f"<q:DigitalInputs token={quoteattr(token)}{idle}/>")
    return soap(host, port, SET_INPUTS, "".join(arguments), status=status, schemas=schemas)


def check_contract(host, port, schemas):
    inputs, relays = inventory(host, port, schemas=schemas)
    options = soap(host, port, "GetRelayOutputOptions", schemas=schemas)
    assert [option.get("token") for option in options] == relays
    capabilities = soap(host, port, "GetServiceCapabilities", schemas=schemas)
    counts, = capabilities
    assert (int(counts.get("DigitalInputs")), int(counts.get("RelayOutputs"))) == (len(inputs), len(relays))
    assert counts.get("DigitalInputOptions") == "true"
    for parameters in ["", *(f"<q:Token>{escape(token)}</q:Token>" for token in inputs)]:
        response = soap(host, port, INPUT_OPTIONS, parameters, schemas=schemas)
        assert response.tag == f"{{{IO}}}{INPUT_OPTIONS}Response"
        options, = response
        assert options.tag == f"{{{IO}}}DigitalInputOptions"
        assert [(state.tag, state.text) for state in options] == [
            (f"{{{IO}}}IdleState", "open"), (f"{{{IO}}}IdleState", "closed")]
    missing_input = soap(host, port, INPUT_OPTIONS, "<q:Token>missing-input</q:Token>",
                         status=400, schemas=schemas)
    assert missing_input.tag == f"{{{S}}}Fault"
    code = missing_input.find(f"{{{S}}}Code")
    assert code.findtext(f"{{{S}}}Value") == "s:Sender"
    assert code.findtext(f"{{{S}}}Subcode/{{{S}}}Value") == "ter:InvalidArgVal"
    assert code.findtext(f"{{{S}}}Subcode/{{{S}}}Subcode/{{{S}}}Value") == "ter:NoConfig"
    fault = set_relay(host, port, "missing-relay", True, schemas=schemas, status=400)
    assert fault.findtext(f"{{{S}}}Code/{{{S}}}Subcode/{{{S}}}Subcode/{{{S}}}Value") == "ter:RelayToken"
    print("PASS DeviceIO inventory, options, capabilities, compatibility operations and fault")


def check_input_settings(host, port, inputs, schemas):
    first, second = inputs
    expected = {first: "open", second: "open"}
    assert input_idle_states(host, port, schemas) == expected
    response = set_input_idle_states(host, port, [(first, "closed"), (second, None)], schemas)
    assert response.tag == f"{{{IO}}}{SET_INPUTS}Response" and not len(response) and not response.text
    expected[first] = "closed"
    assert input_idle_states(host, port, schemas) == expected
    for token, fault_type in ((second, "SettingsInvalid"), ("missing-input", "NoConfig")):
        settings = [(second, "closed"), (token, "open")]
        fault = set_input_idle_states(host, port, settings, schemas, status=400)
        code = fault.find(f"{{{S}}}Code")
        assert code.findtext(f"{{{S}}}Value") == "s:Sender"
        assert code.findtext(f"{{{S}}}Subcode/{{{S}}}Value") == "ter:InvalidArgVal"
        assert code.findtext(f"{{{S}}}Subcode/{{{S}}}Subcode/{{{S}}}Value") == f"ter:{fault_type}"
        if fault_type == "SettingsInvalid":
            assert fault.findtext(f"{{{S}}}Detail/{{{IO}}}Token") == token
        assert input_idle_states(host, port, schemas) == expected
    set_input_idle_states(host, port, [(first, "open")], schemas)
    print("PASS Digital Input configuration readback and atomic SOAP faults")


def io_properties(messages, operation):
    states = {}
    for message in messages:
        topic = message.findtext(f"{{{W}}}Topic")
        if topic not in (INPUT_TOPIC, RELAY_TOPIC):
            continue
        payload = message.find(f"{{{W}}}Message/{{{T}}}Message")
        if payload.get("PropertyOperation") != operation:
            continue
        source, = payload.find(f"{{{T}}}Source")
        assert source.get("Name") == ("RelayToken" if topic == RELAY_TOPIC else "InputToken")
        data, = payload.find(f"{{{T}}}Data")
        assert data.get("Name") == "LogicalState"
        identity = topic, source.get("Value")
        assert identity not in states, (identity, messages)
        states[identity] = data.get("Value")
    return states


def check_events(host, port):
    inputs, relays = inventory(host, port)
    assert len(inputs) == 2 and len(relays) == 1, (inputs, relays)
    relay, = relays
    endpoint = f"http://{host}:{port}/onvif/event_service"
    properties = call(endpoint, "GetEventProperties")
    device, = properties.findall(f".//{{{TOPICS}}}Device")
    trigger, = [node for node in device if node.tag.rsplit("}", 1)[-1] == "Trigger"]
    for topic, token, kind in (("DigitalInput", "InputToken", "xsd:boolean"), ("Relay", "RelayToken", "tt:RelayLogicalState")):
        node, = [node for node in trigger if node.tag.rsplit("}", 1)[-1] == topic]
        description = node.find(f"{{{T}}}MessageDescription")
        assert description.get("IsProperty") == "true"
        assert description.find(f"{{{T}}}Source/{{{T}}}SimpleItemDescription").get("Name") == token
        assert description.find(f"{{{T}}}Data/{{{T}}}SimpleItemDescription").get("Type") == kind

    subscriptions = []
    try:
        for expression in ("topic:Device/Trigger//.", "topic:Device/Trigger//.", "topic:Device/Trigger/Relay"):
            body = topic_filter(expression, CONCRETE_SET)
            subscription = call(endpoint, "CreatePullPointSubscription", body)
            subscriptions.append(subscription.findtext(f".//{{{A}}}Address"))
        for index, url in enumerate(subscriptions):
            expected = {(RELAY_TOPIC, relay): "inactive"}
            if index < 2:
                expected.update({(INPUT_TOPIC, token): "false" for token in inputs})
            assert io_properties(pull(url), "Initialized") == expected

        for active in (True, False):
            set_relay(host, port, relay, active, io=active)
            set_relay(host, port, relay, active, io=not active)
            for index, url in enumerate(subscriptions):
                expected = {(RELAY_TOPIC, relay): "active" if active else "inactive"}
                if index < 2:
                    expected.update({(INPUT_TOPIC, token): str(active).lower() for token in inputs})
                assert io_properties(pull(url), "Changed") == expected
                assert not pull(url, timeout="PT0S")
                call(url, "SetSynchronizationPoint")
                assert io_properties(pull(url), "Initialized") == expected
        print("PASS sibling topics, PullPoint initialization, filtered fan-out, duplicate suppression and synchronization")
    finally:
        for url in subscriptions:
            call(url, "Unsubscribe")


def metadata_paths(host, port):
    from metadata_configuration_smoke import M, M2, attach, soap as media, stream_path
    selections = (
        ("ProfileToken0", "MetadataToken0", False, "alias:Device/Trigger//."),
        ("ProfileToken0_1", "MetadataToken0_1", True, "alias:Device/Trigger//."),
        ("ProfileToken1", "MetadataToken1", False, "alias:VideoSource/MotionAlarm"),
    )
    paths = []
    for profile, token, media2, expression in selections:
        root = media(host, port, "GetMetadataConfiguration", f"<m:ConfigurationToken>{token}</m:ConfigurationToken>")
        configuration = root.find(f".//{{{M}}}Configuration")
        configuration.tag = f"{{{M2 if media2 else M}}}Configuration"
        events = configuration.find(f"{{{T}}}Events")
        events.clear()
        filters = ET.SubElement(events, f"{{{T}}}Filter")
        ET.SubElement(filters, f"{{{W}}}TopicExpression", Dialect=CONCRETE_SET).text = expression
        body = ET.tostring(configuration, encoding="unicode")
        if not media2:
            body += "<m:ForcePersistence>true</m:ForcePersistence>"
        media(host, port, "SetMetadataConfiguration", body, media2)
        attach(host, port, profile, token, media2)
        paths.append(stream_path(host, port, profile, media2))
    return paths


def check_metadata(host, port, rtsp_port):
    from rtsp_metadata_smoke import Receiver

    inputs, relays = inventory(host, port)
    relay, = relays
    paths = metadata_paths(host, port)

    def states(document, operation):
        return io_properties(document.findall(f".//{{{W}}}NotificationMessage"), operation)

    with ExitStack() as stack:
        receivers = []
        for path in paths:
            receiver = Receiver(host, rtsp_port, path, "tcp")
            stack.callback(receiver.close)
            receivers.append(receiver)
        included = receivers[:2]
        excluded = receivers[2]
        expected = {(RELAY_TOPIC, relay): "inactive", **{(INPUT_TOPIC, token): "false" for token in inputs}}
        for receiver in included:
            assert states(receiver.document(initialized=True), "Initialized") == expected
        for _ in range(2):
            assert not states(excluded.document(), "Initialized")
        for active in (True, False):
            set_relay(host, port, relay, active, io=active)
            expected = {(RELAY_TOPIC, relay): "active" if active else "inactive",
                        **{(INPUT_TOPIC, token): str(active).lower() for token in inputs}}
            for receiver in included:
                assert states(receiver.document(changed=True), "Changed") == expected
            for _ in range(2):
                assert not states(excluded.document(), "Changed")
    print("PASS Media and Media2 I/O metadata on separate channels and excluding filter")


def configure_workflow(config, mixed_video=False):
    from rtsp_backchannel_smoke import clone_channel

    root = Path(__file__).resolve().parents[1]
    shutil.copytree(root / "server_configs", config,
                    ignore=shutil.ignore_patterns("device_io_state.json", "osd_state.json", "ptz_state.json",
                                                  "recording_archive.json"))
    common_path = config / "common.config"
    common = json.loads(common_path.read_text())
    common["authentication"] = "none"
    common["recording"]["initialize_archive"] = False
    common["https"]["enabled"] = False
    common_path.write_text(json.dumps(common))
    discovery_path = config / "discovery.config"
    discovery = json.loads(discovery_path.read_text())
    discovery["interface_ipv4"] = "127.0.0.1"
    discovery_path.write_text(json.dumps(discovery))
    topology_path = config / "channels.config"
    topology = json.loads(topology_path.read_text())
    for index in range(1, 3 if mixed_video else 2):
        channel = clone_channel(topology["channels"][0], index)
        channel["name"] = f"Channel {index + 1}"
        channel["media"]["PTZ"] = []
        channel["media"]["PTZConfigurationOptions"] = []
        for profile in channel["media"]["MediaProfiles"]:
            profile.pop("PTZ", None)
        for source in channel["media"]["VideoSource"]:
            source["CompatiblePtzNodes"] = []
        for output in channel["media"]["AudioOutput"]:
            output["OutputToken"] += f"_{index}"
        topology["channels"].append(channel)
    topology_path.write_text(json.dumps(topology))
    media2_path = config / "media2.config"
    media2 = json.loads(media2_path.read_text())
    media2["GetServiceCapabilities2"]["ProfileCapabilities"]["MaximumNumberOfProfiles"] = 7 if mixed_video else 5
    media2_path.write_text(json.dumps(media2))
    osd_path = config / "osd.config"
    osd_path.write_text(json.dumps({"assets": {}, "overlays": []}))


def configure_channel_inputs(config, path, browser):
    from admin_session import urlopen
    from urllib.error import HTTPError

    with urlopen("http://127.0.0.1:8080/admin/api/configuration") as response:
        files = json.load(response)["files"]
    saved = next(entry for entry in files if entry["name"] == "channels.config")
    topology_file = config / "channels.config"
    original = topology_file.read_bytes()
    draft = json.loads(saved["document"])
    draft["channels"][0]["videoSource"]["input"] = {"mode": "synthetic"}
    draft["channels"][1]["videoSource"]["input"] = {"mode": "file", "path": str(path) + ".missing"}
    url = "http://127.0.0.1:8080/admin/api/configuration"

    def save():
        command = {"file": "channels.config", "revision": saved["revision"], "document": json.dumps(draft)}
        request = Request(url, json.dumps(command).encode(),
                          {"Content-Type": "application/json", "X-ONVIF-Admin": "configuration"})
        with urlopen(request) as response:
            return json.load(response)

    try:
        save()
    except HTTPError as error:
        assert error.code == 422, (error.code, error.read())
        assert any(issue["path"] == "/channels/1/videoSource/input/path"
                   for issue in json.load(error)["validation_errors"])
    else:
        raise AssertionError("The server accepted an unavailable JPEG input")
    assert topology_file.read_bytes() == original

    if browser:
        from admin_session import browser_login
        from selenium import webdriver
        from selenium.webdriver.chrome.service import Service
        from selenium.webdriver.support.ui import Select, WebDriverWait

        options = webdriver.ChromeOptions()
        for flag in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--window-size=1440,1000"):
            options.add_argument(flag)
        with webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options) as page:
            browser_login(page, destination="channels")
            wait = WebDriverWait(page, 10)
            for token, mode in (("Channel0", "synthetic"), ("Channel1", "file")):
                selector = f'details[data-channel="{token}"]'
                details = wait.until(lambda driver: driver.find_element("css selector", selector))
                page.execute_script("arguments[0].open = true", details)
                fieldset = details.find_element("xpath", "./fieldset[legend='Video input']")
                source = fieldset.find_element("tag name", "select")
                page.execute_script("arguments[0].scrollIntoView({block: 'center'})", source)
                Select(source).select_by_value(mode)
                if mode == "file":
                    page.find_element("css selector", selector + ' input[data-configuration-key="path"]').send_keys(str(path))
            button = page.find_element("css selector", "#channels-editor button[type='submit']")
            page.execute_script("arguments[0].form.requestSubmit(arguments[0])", button)
            wait.until(lambda driver: driver.find_element("id", "configuration-saved-dialog").is_displayed())
            page.get("http://127.0.0.1:8080/admin/io")
            relay_tokens = [entry["token"] for entry in admin_io()["relays"]]
            wait.until(lambda driver: [row.text for row in driver.find_elements("css selector", ".io-relay strong")]
                       == relay_tokens)
            assert page.find_element("id", "io-relay-count").text == "2 running · 1 saved"
    else:
        draft["channels"][1]["videoSource"]["input"]["path"] = str(path)
        assert save()["restart_required"]
    channels = json.loads(topology_file.read_text())["channels"]
    assert channels[0]["videoSource"]["input"] == {"mode": "synthetic"}
    assert channels[1]["videoSource"]["input"] == {"mode": "file", "path": str(path)}
    print("PASS per-channel source settings staged for restart and unavailable JPEG path rejected")


def admin_io(command=None, suffix=""):
    from admin_session import urlopen

    request = Request("http://127.0.0.1:8080/admin/api/io" + suffix,
                      None if command is None else json.dumps(command).encode(),
                      {"Content-Type": "application/json", "X-ONVIF-Admin": "io"})
    from urllib.error import HTTPError

    try:
        with urlopen(request, timeout=10) as response:
            return json.load(response)
    except HTTPError as error:
        raise AssertionError((error.code, error.read())) from error


def save_io(*, inputs=None, relays=None, wires=None):
    state = admin_io()
    return admin_io({"action": "save", "revision": state["revision"],
                     "pendingInputs": state["pendingInputs"] if inputs is None else inputs,
                     "pendingRelays": state["pendingRelays"] if relays is None else relays,
                     "simulation": {"enabled": False, "automatic": False, "interval": 30},
                     "relays": state["relays"] if wires is None else wires})


def osd_bindings(node):
    from media2_osd_smoke import EXT

    return [dict(kind=port.get("Kind"), token=port.get("Token"))
            for port in node.findall(f".//{{{EXT}}}Ports/{{{EXT}}}Port")]


def check_osd_catalog(input_token, relay):
    from media2_osd_smoke import EXT, OTHER, admin_change, admin_overlay, admin_source, options, osds, update_osd
    from media_profile_lifecycle_smoke import fault

    ports = [dict(kind="DigitalInput", token=input_token), dict(kind="RelayOutput", token=relay)]
    state = admin_source(OTHER)
    assert all(port in state["options"]["ports"] for port in ports)
    choices = options(OTHER).findall(f".//{{{EXT}}}Port")
    assert all(any(node.attrib == {"Kind": port["kind"], "Token": port["token"]} for node in choices)
               for port in ports)
    overlay = admin_overlay(position="UpperLeft", fields=[], ports=ports,
                            background=dict(red=235, green=0, blue=0, transparency=0))
    overlay.pop("x")
    overlay.pop("y")
    token = admin_change(state, "create", overlay=overlay)["token"]
    node, = osds(token=token)
    assert osd_bindings(node) == ports
    style = node.find(f"{{{T}}}TextString")
    style.remove(style.find(f"{{{T}}}Extension"))
    style.find(f"{{{T}}}FontSize").text = "28"
    update_osd(node)
    node, = osds(token=token)
    assert osd_bindings(node) == ports

    options_node = node.find(f".//{{{EXT}}}Ports")
    options_node[:] = list(reversed(options_node))
    update_osd(node)
    saved, = admin_source(OTHER)["overlays"]
    assert saved["fontSize"] == 28 and saved["ports"] == list(reversed(ports))
    options_node[0].set("Token", input_token)
    fault(update_osd(node, expected=500), "Receiver", "InvalidArgVal", "ConfigModify")
    assert admin_source(OTHER)["overlays"] == [saved]
    print("PASS typed OSD bindings round-trip through Media2 and WebUI, preserve style edits and reject wrong kinds")
    return token, saved["ports"]


def observe_video(frames, payload, expected):
    from jpeg_video_smoke import crop, decode, read_timestamp

    region = (1268, 64)
    observed = ""
    for _ in range(20):
        (width, _), pixels = decode(next(frames), payload, full=True)
        sampled = crop(pixels, width, 4, 4, region)
        observed = read_timestamp(sampled, region, red_panel=True, alphabet=None).casefold()
        if all(word in observed for word in expected):
            return
        for _ in range(4):
            next(frames)
    raise AssertionError((expected, observed))


def check_active_workflow(host, port, ports, relay, log, schemas, browser=False, file_video=False, mixed_video=False):
    from jpeg_video_smoke import RESOLUTION, crop, decode, jpeg_frames, video_packets
    from media_profile_lifecycle_smoke import uri
    from metadata_configuration_smoke import M2, soap as media
    from rtsp_metadata_smoke import Receiver

    paths = metadata_paths(host, port)
    event = f"http://{host}:{port}/onvif/event_service"
    filter = topic_filter("topic:Device/Trigger//.", CONCRETE_SET)
    subscribed = call(event, "CreatePullPointSubscription", filter)
    url = subscribed.findtext(f".//{{{A}}}Address")
    inputs = ports[:2]
    with ExitStack() as stack:
        stack.callback(call, url, "Unsubscribe")
        reader = Receiver(host, 8554, paths[1], "tcp")
        stack.callback(reader.close)
        tracks = [b"video", b"audio", b"application"]
        payload, packets = stack.enter_context(video_packets(uri("media", "ProfileToken0_1"), tracks))
        frames = jpeg_frames(packets, payload, RESOLUTION)
        plain_profile = "ProfileToken0_2" if mixed_video else "ProfileToken0"
        plain_payload, plain_packets = stack.enter_context(video_packets(uri("media", plain_profile), tracks))
        plain = jpeg_frames(plain_packets, plain_payload, RESOLUTION)
        plain_region = lambda: crop(decode(next(plain), plain_payload, full=True)[1], RESOLUTION[0], 4, 4, (400, 40))
        unaffected = plain_region()
        synthetic_frames = None
        if mixed_video:
            synthetic_payload, synthetic_packets = stack.enter_context(video_packets(uri("media", "ProfileToken0"), tracks))
            synthetic_frames = jpeg_frames(synthetic_packets, synthetic_payload, RESOLUTION)
            jpeg_pixel = lambda stream, pay: crop(decode(next(stream), pay, full=True)[1], RESOLUTION[0], 200, 200, (1, 1))
            blue = lambda rgb: rgb[2] > 130 and rgb[2] > max(rgb[:2]) + 80
            file_pixel = jpeg_pixel(frames, payload)
            synthetic_pixel = jpeg_pixel(synthetic_frames, synthetic_payload)
            assert blue(file_pixel), ("File-backed channel did not show the JPEG input", list(file_pixel))
            assert not blue(synthetic_pixel), ("Synthetic channel showed the file input", list(synthetic_pixel))
        shared_frames = None
        if not file_video:
            suffix = "" if mixed_video else "_1"
            created = media(host, port, "CreateProfile",
                            "<m:Name>Compatible OSD share</m:Name>"
                            "<m:Configuration><m:Type>VideoSource</m:Type>"
                            f"<m:Token>VideoSrcConfigToken0{suffix}</m:Token></m:Configuration>"
                            "<m:Configuration><m:Type>VideoEncoder</m:Type>"
                            f"<m:Token>VideoEncoderToken0{suffix}</m:Token></m:Configuration>", True)
            profile = created.findtext(f".//{{{M2}}}Token")
            stack.callback(media, host, port, "DeleteProfile", f"<m:Token>{profile}</m:Token>", True)
            producers = log.read_text().count("Created live video producer")
            shared_payload, shared_packets = stack.enter_context(video_packets(uri("media", profile), [b"video"]))
            shared_frames = jpeg_frames(shared_packets, shared_payload, RESOLUTION)
            observe_video(shared_frames, shared_payload, (":inactive", ":open"))
            assert log.read_text().count("Created live video producer") == producers, "Compatible overlay created a new producer"
        if browser:
            from admin_session import browser_login
            from selenium import webdriver
            from selenium.webdriver.chrome.service import Service
            from selenium.webdriver.support.ui import WebDriverWait

            options = webdriver.ChromeOptions()
            for flag in ("--headless", "--no-sandbox", "--disable-dev-shm-usage",
                         "--disable-background-networking", "--window-size=1440,1000"):
                options.add_argument(flag)
            page = webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options)
            stack.callback(page.quit)
            browser_login(page, destination="io")
            wait = WebDriverWait(page, 10)
            relay_selector = "#io-relays .io-state"
            wait.until(lambda driver: driver.find_element("css selector", relay_selector).text.startswith("Open"))
        expected = {(RELAY_TOPIC, relay): "inactive", **{(INPUT_TOPIC, token): "false" for token in ports}}
        assert io_properties(pull(url), "Initialized") == expected
        document = reader.document(initialized=True)
        assert io_properties(document.findall(f".//{{{W}}}NotificationMessage"), "Initialized") == expected
        observe_video(frames, payload, (":inactive", ":open"))
        if synthetic_frames is not None:
            observe_video(synthetic_frames, synthetic_payload, (":inactive", ":open"))
        for active in (True, False):
            set_relay(host, port, relay, active, io=active)
            expected = {(RELAY_TOPIC, relay): "active" if active else "inactive",
                        **{(INPUT_TOPIC, token): str(active).lower() for token in inputs}}
            assert io_properties(pull(url), "Changed") == expected
            document = reader.document(changed=True)
            assert io_properties(document.findall(f".//{{{W}}}NotificationMessage"), "Changed") == expected
            status = admin_io(suffix="/status")
            assert [(port["active"] == "true") for port in status["inputs"]] == [active, active, False]
            assert status["relays"][0]["closed"] == str(active).lower()
            labels = (":active", ":closed") if active else (":inactive", ":open")
            observe_video(frames, payload, labels)
            if synthetic_frames is not None:
                observe_video(synthetic_frames, synthetic_payload, labels)
            assert plain_region() == unaffected, "Source without a port overlay changed"
            if shared_frames is not None:
                observe_video(shared_frames, shared_payload, labels)
                assert log.read_text().count("Created live video producer") == producers, "Port transition replaced the producer"
            if browser:
                expected_label = "Closed" if active else "Open"
                wait.until(lambda driver: driver.find_element("css selector", relay_selector).text.startswith(expected_label))
        for idle, logical_state in (("closed", "true"), ("open", "false")):
            set_input_idle_states(host, port, [(inputs[0], idle)], schemas)
            expected = {(INPUT_TOPIC, inputs[0]): logical_state}
            assert io_properties(pull(url), "Changed") == expected
            document = reader.document(changed=True)
            assert io_properties(document.findall(f".//{{{W}}}NotificationMessage"), "Changed") == expected
            revision = admin_io()["revision"]
            set_input_idle_states(host, port, [(inputs[0], idle)], schemas)
            assert admin_io()["revision"] == revision
            assert not pull(url, timeout="PT0S")
    print("PASS synchronized SOAP actuation, I/O status, PullPoint, RTSP metadata and decoded live video")
    if mixed_video:
        print("PASS open synthetic and JPEG file channels reflected the same relay command")


def check_web_relay_modes(host, port, ports, relay, schemas):
    from admin_session import browser_login
    from rtsp_metadata_smoke import Receiver
    from selenium import webdriver
    from selenium.common.exceptions import StaleElementReferenceException
    from selenium.webdriver.chrome.service import Service
    from selenium.webdriver.common.keys import Keys
    from selenium.webdriver.support.ui import Select, WebDriverWait

    def expected(active, closed, inputs):
        return {(RELAY_TOPIC, relay): "active" if active else "inactive",
                **{(INPUT_TOPIC, token): str(closed).lower() for token in inputs}}

    def metadata(receiver, operation):
        document = receiver.document(initialized=operation == "Initialized", changed=operation == "Changed")
        return io_properties(document.findall(f".//{{{W}}}NotificationMessage"), operation or "Changed")

    options = webdriver.ChromeOptions()
    for flag in ("--headless", "--no-sandbox", "--disable-dev-shm-usage",
                 "--disable-background-networking", "--window-size=1440,1000"):
        options.add_argument(flag)
    paths = metadata_paths(host, port)
    event = f"http://{host}:{port}/onvif/event_service"
    with ExitStack() as stack:
        page = webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options)
        stack.callback(page.quit)
        browser_login(page, destination="io")
        wait = WebDriverWait(page, 8, poll_frequency=0.1, ignored_exceptions=(StaleElementReferenceException,))

        def find(selector):
            return page.find_element("css selector", selector)

        def observe(active, closed):
            status = f"{'Closed' if closed else 'Open'} · {'Active' if active else 'Inactive'}"
            wait.until(lambda _: find("#io-relays .io-state").text == status)
            assert ("closed" in find("#io-relays .io-contact").get_attribute("class").split()) == closed
            input_rows = page.find_elements("css selector", "#io-inputs .io-port")
            for index, row in enumerate(input_rows):
                driven = closed and index < 2
                assert row.find_element("css selector", ".io-state").text == ("Active" if driven else "Inactive")
                assert ("lit" in row.find_element("css selector", ".io-led").get_attribute("class").split()) == driven

        def click(label):
            button = find(f'[aria-label="{label} {relay}"]')
            wait.until(lambda _: button.is_enabled())
            button.click()
            wait.until(lambda _: button.is_enabled())

        with ExitStack() as subscriptions:
            response = call(event, "CreatePullPointSubscription",
                            topic_filter("topic:Device/Trigger//.", CONCRETE_SET))
            url = response.findtext(f".//{{{A}}}Address")
            subscriptions.callback(call, url, "Unsubscribe")
            receivers = []
            for path in paths[:2]:
                receiver = Receiver(host, 8554, path, "tcp")
                subscriptions.callback(receiver.close)
                receivers.append(receiver)

            def changed(active, closed, tokens):
                transition = expected(active, closed, tokens)
                assert io_properties(pull(url, timeout="PT8S"), "Changed") == transition
                for receiver in receivers:
                    assert metadata(receiver, "Changed") == transition
                observe(active, closed)

            def quiet():
                assert not pull(url, timeout="PT0S")
                for receiver in receivers:
                    for _ in range(2):
                        assert not metadata(receiver, None)

            observe(False, False)
            assert relay_settings(host, port, relay, schemas=schemas) == ("Bistable", "PT0S", "open")
            configuration = admin_io()
            assert io_properties(pull(url), "Initialized") == expected(False, False, ports)
            for receiver in receivers:
                assert metadata(receiver, "Initialized") == expected(False, False, ports)
            Select(find('[name="relayIdleState"]')).select_by_value("closed")
            click("Activate")
            changed(True, True, ports[:2])
            click("Activate")
            quiet()
            observe(True, True)
            click("Deactivate")
            changed(False, False, ports[:2])
            assert admin_io() == configuration
            assert find('[name="relayIdleState"]').get_property("value") == "closed"

            def edit():
                Select(find('[name="relayMode"]')).select_by_value("Monostable")
                Select(find('[name="relayIdleState"]')).select_by_value("closed")
                delay = find('[name="relayDelay"]')
                wait.until(lambda _: delay.is_displayed() and delay.is_enabled())
                delay.clear()
                delay.send_keys("5000")

            edit()
            soap(host, port, "SetRelayOutputSettings",
                 f"<q:RelayOutputToken>{relay}</q:RelayOutputToken><q:Properties>"
                 "<tt:Mode>Bistable</tt:Mode><tt:DelayTime>PT0S</tt:DelayTime><tt:IdleState>open</tt:IdleState>"
                 "</q:Properties>", io=False, schemas=schemas)
            find("#io-save").send_keys(Keys.ENTER)
            wait.until(lambda _: "changed since" in find("#io-message").text)
            assert find('[name="relayDelay"]').get_property("value") == "5000"
            find("#io-reload").send_keys(Keys.ENTER)
            page.switch_to.alert.accept()
            wait.until(lambda _: find('[name="relayMode"]').get_property("value") == "Bistable")
            edit()
            find("#io-save").send_keys(Keys.ENTER)
            wait.until(lambda _: "settings saved" in find("#io-message").text)
            observe(False, True)
            assert relay_settings(host, port, relay, schemas=schemas) == ("Monostable", "PT5S", "closed")
            configuration = admin_io()
            contact_change = {(INPUT_TOPIC, token): "true" for token in ports[:2]}
            assert io_properties(pull(url), "Changed") == contact_change
            for receiver in receivers:
                assert metadata(receiver, "Changed") == contact_change

            click("Activate")
            started = time.monotonic()
            changed(True, False, ports[:2])
            time.sleep(max(0, started + 2.5 - time.monotonic()))
            click("Activate")
            time.sleep(max(0, started + 5.3 - time.monotonic()))
            assert not pull(url, timeout="PT0S")
            observe(True, False)
            changed(False, True, ports[:2])
            quiet()

            click("Activate")
            started = time.monotonic()
            changed(True, False, ports[:2])
            click("Deactivate")
            changed(False, True, ports[:2])
            time.sleep(max(0, started + 5.3 - time.monotonic()))
            quiet()
            observe(False, True)
            assert admin_io() == configuration
    print("PASS WebUI relay settings, stale SOAP revision, bistable hold, monostable refresh and cancellation, "
          "browser indicators, PullPoint and Media/Media2 notifications without duplicates")


def workflow(binary, schemas, network=False, browser=False, file_video=False, mixed_video=False):
    from media2_osd_smoke import OTHER, admin_change, admin_source, osds
    from media_profile_lifecycle_smoke import running

    host, port = "127.0.0.1", 8080
    with tempfile.TemporaryDirectory(prefix="osrv-io-workflow-") as directory:
        config = Path(directory) / "configs"
        configure_workflow(config, mixed_video)
        if file_video or mixed_video:
            solid = config / ("solid00.jpeg" if mixed_video else "solid.jpeg")
            subprocess.run(["gst-launch-1.0", "-q", "videotestsrc", "num-buffers=1", "pattern=blue", "!",
                            "video/x-raw,format=I420,width=160,height=80", "!", "jpegenc", "!", "filesink",
                            f"location={solid}"], check=True, timeout=10)
            if mixed_video:
                shutil.copyfile(solid, config / "solid01.jpeg")
            if file_video:
                common_path = config / "common.config"
                common = json.loads(common_path.read_text())
                common["fileStreaming"] = {"enabled": True, "filePath": str(solid)}
                common_path.write_text(json.dumps(common))
        with running(str(binary.resolve()), config):
            starting_inputs, starting_relays = inventory(host, port, schemas=schemas)
            assert len(starting_inputs) == 2 and starting_relays == ["relay_output0", "relay_output1"]
            assert [entry["token"] for entry in admin_io()["relays"]] == starting_relays
            assert [entry["token"] for entry in admin_io(suffix="/status")["relays"]] == starting_relays
            check_contract(host, port, schemas)
            check_input_settings(host, port, starting_inputs, schemas)
            result = save_io(inputs=3, relays=1)
            assert (result["pendingInputs"], result["pendingRelays"]) == (3, 1)
            assert inventory(host, port) == (starting_inputs, starting_relays)
            if network:
                subprocess.run([sys.executable, str(Path(__file__).with_name("network_smoke.py"))], check=True)
            if mixed_video:
                configure_channel_inputs(config, config / "solid%02d.jpeg", browser)

        with running(str(binary.resolve()), config):
            ports, relays = inventory(host, port, schemas=schemas)
            relay, = relays
            assert relay == starting_relays[0]
            assert ports[:2] == starting_inputs and len(ports) == 3
            save_io(wires=[dict(token=relay, inputs=ports[:2])])
            token, bindings = check_osd_catalog(ports[1], relay)
            if mixed_video:
                template = admin_source(OTHER)["overlays"][0]
                overlay = {key: value for key, value in template.items()
                           if key not in {"token", "x", "y", "dateFormat", "timeFormat"}}
                admin_change(admin_source(), "create", overlay=overlay)
            check_active_workflow(host, port, ports, relay, config.parent / "server.log", schemas,
                                  browser, file_video, mixed_video)
            if browser:
                check_web_relay_modes(host, port, ports, relay, schemas)
            set_input_idle_states(host, port, [(ports[2], "closed")], schemas)

        with running(str(binary.resolve()), config):
            assert inventory(host, port) == (ports, relays)
            assert input_idle_states(host, port, schemas) == dict(zip(ports, ("open", "open", "closed")))
            assert [(item["token"], item["inputs"]) for item in admin_io()["relays"]] == [(relay, ports[:2])]
            assert osd_bindings(osds(token=token)[0]) == bindings
            if browser:
                assert admin_io()["relays"][0]["settings"] == {
                    "mode": "Monostable", "idleState": "closed", "delayMilliseconds": "5000"}
                assert relay_settings(host, port, relay, schemas=schemas) == ("Monostable", "PT5S", "closed")
                assert admin_io(suffix="/status")["relays"] == [{"token": relay, "active": "false", "closed": "true"}]
                print("PASS WebUI relay settings survive restart, with the relay inactive at its configured idle contact")
            save_io(inputs=1)

        with running(str(binary.resolve()), config):
            assert inventory(host, port) == (ports[:1], relays)
            state = admin_source(OTHER)
            assert state["overlays"][0]["ports"] == bindings
            assert bindings[1] not in state["options"]["ports"]
            assert [(item["token"], item["inputs"]) for item in admin_io()["relays"]] == [(relay, ports[:1])]
            from jpeg_video_smoke import RESOLUTION, jpeg_frames, video_packets
            from media_profile_lifecycle_smoke import uri

            tracks = [b"video", b"audio", b"application"]
            with video_packets(uri("media", "ProfileToken0_1"), tracks) as (payload, packets):
                observe_video(jpeg_frames(packets, payload, RESOLUTION), payload,
                              (":unavailable", ":closed" if browser else ":open"))

        topology = config / "channels.config"
        channels = json.loads(topology.read_text())
        channels["channels"].pop()
        topology.write_text(json.dumps(channels))
        with running(str(binary.resolve()), config):
            assert inventory(host, port) == (ports[:1], relays)
        print("PASS pending counts, restart persistence, retired OSD selection and channel-independent inventory")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--contract", type=Path, help="Prepared pinned ONVIF 26.06 schema cache")
    parser.add_argument("--events", action="store_true", help="Exercise PullPoint with two inputs linked to one relay")
    parser.add_argument("--metadata", action="store_true", help="Configure and check RTSP metadata on a two-channel fixture")
    parser.add_argument("--rtsp-port", type=int, default=8554)
    parser.add_argument("--binary", type=Path, help="Run the complete workflow on a temporary two-channel configuration")
    parser.add_argument("--network", action="store_true", help="Run network_smoke.py against the workflow fixture")
    parser.add_argument("--browser", action="store_true", help="Open the I/O page alongside the workflow streams")
    source_mode = parser.add_mutually_exclusive_group()
    source_mode.add_argument("--file-video", action="store_true", help="Run the workflow with the global JPEG file source")
    source_mode.add_argument("--mixed-video", action="store_true", help="Exercise simultaneous synthetic and JPEG channels")
    args = parser.parse_args()
    schemas = None
    if args.contract:
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "experiments" / "rtsp_metadata"))
        from contract import load_schema, load_service_schema

        schemas = {
            DEVICE: load_service_schema(args.contract, "wsdl/ver10/device/wsdl/devicemgmt.wsdl", "26.06"),
            IO: load_service_schema(args.contract, "wsdl/ver10/deviceio.wsdl", "26.06"),
            S: load_schema(args.contract, resource_faults=True, release="26.06"),
        }
    if args.binary:
        if schemas:
            import rtsp_http_smoke

            rtsp_http_smoke.SCHEMAS["media2"] = load_service_schema(
                args.contract, "wsdl/ver20/media/wsdl/media.wsdl", "26.06")
            rtsp_http_smoke.FAULT_SCHEMA = schemas[S]
        workflow(args.binary, schemas, args.network, args.browser, args.file_video, args.mixed_video)
        return
    check_contract(args.host, args.port, schemas)
    if args.events:
        check_events(args.host, args.port)
    if args.metadata:
        check_metadata(args.host, args.port, args.rtsp_port)


if __name__ == "__main__":
    main()
