#!/usr/bin/env python3
"""Exercise PTZ across both Media endpoints, Event and a clean restart."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape

from authentication_smoke import call as auth_call, envelope, token as username_token
from event_delivery_smoke import A, T, call as event_call, pull, topic_filter
from https_smoke import values
from media_profile_lifecycle_smoke import association, change, create, delete, fault, running
from rtsp_backchannel_smoke import clone_channel
from rtsp_http_smoke import NAMESPACES, ROOT, SCHEMAS, soap

NS = "http://www.onvif.org/ver20/ptz/wsdl"
OSRV = "urn:onvif-server-emulator:topics"
EVENT = "http://127.0.0.1:8080/onvif/event_service"
MAIN = "ProfileToken0"
SIBLING = "ProfileToken1"
SECOND = MAIN + "_1"
CONFIG = "PtzConfig_0"
SECOND_CONFIG = CONFIG + "_1"
NAMESPACES["ptz"] = NS


def xml(name, value, prefix="t"):
    return f"<{prefix}:{name}>{escape(str(value))}</{prefix}:{name}>"


def ptz(operation, profile=MAIN, arguments="", expected=200):
    body = xml("ProfileToken", profile) if profile else ""
    return soap("http", 8080, "ptz", operation, body + arguments, expected=expected)


def status(profile=MAIN):
    response = ptz("GetStatus", profile)
    position = response.find(f".//{{{T}}}Position")
    pan_tilt = position.find(f"{{{T}}}PanTilt")
    zoom = position.find(f"{{{T}}}Zoom")
    coordinates = tuple(float(value) for value in (pan_tilt.get("x"), pan_tilt.get("y"), zoom.get("x")))
    movement = response.find(f".//{{{T}}}MoveStatus")
    return coordinates, [item.text for item in movement]


def vector(name, pan_tilt=None, zoom=None):
    value = f'<t:{name} xmlns:tt="{T}">'
    if pan_tilt is not None:
        value += f'<tt:PanTilt x="{pan_tilt[0]}" y="{pan_tilt[1]}"/>'
    if zoom is not None:
        value += f'<tt:Zoom x="{zoom}"/>'
    return value + f"</t:{name}>"


def wait_position(expected, profile=MAIN):
    for _ in range(60):
        position, movement = status(profile)
        if all(abs(a - b) < 1e-5 for a, b in zip(position, expected)) and movement == ["IDLE", "IDLE"]:
            return
        time.sleep(.05)
    raise AssertionError((expected, position, movement))


def configure(directory):
    config = directory / "config"
    shutil.copytree(ROOT / "server_configs", config)
    path = config / "common.config"
    common = json.loads(path.read_text())
    common["authentication"] = "none"
    common["recording"]["initialize_archive"] = False
    path.write_text(json.dumps(common))
    path = config / "discovery.config"
    discovery = json.loads(path.read_text())
    discovery["interface_ipv4"] = "127.0.0.1"
    path.write_text(json.dumps(discovery))
    path = config / "media2.config"
    media2 = json.loads(path.read_text())
    media2["GetServiceCapabilities2"]["ProfileCapabilities"]["MaximumNumberOfProfiles"] = 12
    path.write_text(json.dumps(media2))
    path = config / "channels.config"
    document = json.loads(path.read_text())
    second_channel = clone_channel(document["channels"][0], 1)
    for output in second_channel["media"]["AudioOutput"]:
        output["OutputToken"] += "_1"
    document["channels"].append(second_channel)
    path.write_text(json.dumps(document))
    path = config / "ptz.config"
    document = json.loads(path.read_text())
    second = dict(document["Nodes"][0], token="PTZNodeToken_1_1", FixedHomePosition=True,
                  HomePosition={"pan": -.25, "tilt": 0, "zoom": 0},
                  AuxiliaryCommands=document["Nodes"][0]["AuxiliaryCommands"] + ["osrv:Heater|On", "osrv:Heater|Off"])
    document["Nodes"].append(second)
    path.write_text(json.dumps(document))
    return config


def verify_inventory():
    nodes = ptz("GetNodes", None).findall(f".//{{{NS}}}PTZNode")
    assert len(nodes) == 2
    for node, auxiliary_count in zip(nodes, (9, 11)):
        assert len(node.find(f"{{{T}}}SupportedPTZSpaces")) == 8
        assert len(node.findall(f"{{{T}}}AuxiliaryCommands")) == auxiliary_count
    caps = ptz("GetServiceCapabilities", None).find(f".//{{{NS}}}Capabilities")
    device = soap("http", 8080, "device", "GetServices", xml("IncludeCapability", "true"))
    assert device.find(f".//{{{NS}}}Capabilities").attrib == caps.attrib
    ptz("GetConfigurationOptions", None, xml("ConfigurationToken", CONFIG))
    fault(ptz("GetNode", None, xml("NodeToken", "missing"), 400), "Sender", "InvalidArgVal", "NoEntity")
    fault(ptz("GetConfiguration", None, xml("PTZConfigurationToken", "missing"), 400),
          "Sender", "InvalidArgVal", "NoConfig")
    body = (f'<t:PTZConfiguration xmlns:tt="{T}" token="{CONFIG}"><tt:Name>PTZ smoke</tt:Name>'
            '<tt:UseCount>999</tt:UseCount><tt:NodeToken>PTZNodeToken_1</tt:NodeToken>'
            '<tt:DefaultPTZTimeout>PT1.5S</tt:DefaultPTZTimeout></t:PTZConfiguration>'
            '<t:ForcePersistence>false</t:ForcePersistence>')
    ptz("SetConfiguration", None, body)
    result = ptz("GetConfiguration", None, xml("PTZConfigurationToken", CONFIG))
    assert values(result, "DefaultPTZTimeout") == ["PT1.5S"]
    assert values(result, "UseCount") == ["2"]
    fault(ptz("SetConfiguration", None, body.replace("PT1.5S", "PT101S"), 400),
          "Sender", "InvalidArgVal", "ConfigModify")


def verify_associations_and_motion():
    media_profile = create("media")
    media2_profile = create("media2")
    try:
        for service, profile in (("media", media_profile), ("media2", media2_profile)):
            fault(ptz("GetStatus", profile, expected=400), "Sender", "InvalidArgVal", "NoPTZProfile")
            change(service, "Add", profile, "PTZ", CONFIG)
            association(profile, "PTZ", CONFIG)
        assert [node.get("token") for node in ptz("GetCompatibleConfigurations", MAIN).findall(
            f".//{{{NS}}}PTZConfiguration")] == [CONFIG]
        change("media", "Add", media_profile, "PTZ", SECOND_CONFIG, 400)
        ptz("AbsoluteMove", media_profile, vector("Position", (.4, -.4), .25) +
            vector("Speed", (.5, .5), .5))
        bad_space = vector("Position", (0, 0)).replace(' x="0"', ' space="urn:unsupported" x="0"')
        fault(ptz("AbsoluteMove", MAIN, bad_space, 400), "Sender", "InvalidArgVal", "SpaceNotSupported")
        fault(ptz("RelativeMove", MAIN, vector("Translation", (0, 0)) + vector("Speed", (2, 1)), 400),
              "Sender", "InvalidArgVal", "InvalidSpeed")
        moving, state = status(media2_profile)
        assert 0 < moving[0] < .4 and state == ["MOVING", "MOVING"]
        fault(ptz("AbsoluteMove", MAIN, vector("Position", (2, 0)), 400),
              "Sender", "InvalidArgVal", "InvalidPosition")
        wait_position((.4, -.4, .25), SIBLING)
        assert status(SECOND)[0] == (0, 0, 0)
        ptz("RelativeMove", media2_profile, vector("Translation", (1, -1), -.5))
        wait_position((1, -1, 0), MAIN)
        ptz("ContinuousMove", MAIN, vector("Velocity", (-.25, .25), .25))
        ptz("Stop", MAIN, xml("PanTilt", "true") + xml("Zoom", "false"))
        assert status(MAIN)[1] == ["IDLE", "MOVING"]
        ptz("Stop", MAIN)
        assert status(MAIN)[1] == ["IDLE", "IDLE"]
        ptz("AbsoluteMove", MAIN, vector("Position", (0, 0), 0))
        wait_position((0, 0, 0))
        ptz("ContinuousMove", MAIN, vector("Velocity", (.2, 0)))
        wait_position((.3, 0, 0))
        fault(ptz("ContinuousMove", SECOND, vector("Velocity", (.2, 0)) + xml("Timeout", "PT101S"), 400),
              "Sender", "InvalidArgVal", "TimeoutNotSupported")
        ptz("ContinuousMove", SECOND, vector("Velocity", (.2, 0)) + xml("Timeout", "PT1S"))
        wait_position((.2, 0, 0), SECOND)
        for service, profile in (("media2", media_profile), ("media", media2_profile)):
            change(service, "Remove", profile, "PTZ", CONFIG if service == "media2" else None)
            association(profile, "PTZ", None)
    finally:
        delete("media", media_profile)
        delete("media2", media2_profile)
    fault(ptz("GetStatus", media2_profile, expected=400), "Sender", "InvalidArgVal", "NoProfile")
    delete("media2", MAIN, expected=400)
    ptz("GotoHomePosition", SECOND)
    wait_position((-.25, 0, 0), SECOND)
    fault(ptz("SetHomePosition", SECOND, expected=500), "Receiver", "Action", "CannotOverwriteHome")


def subscribe(expression, namespace=None):
    body = topic_filter(expression, **({"namespace": namespace} if namespace else {}))
    root = event_call(EVENT, "CreatePullPointSubscription", body)
    return root.findtext(f".//{{{A}}}Address")


def get_messages(url, predicate):
    result = []
    for _ in range(5):
        result.extend(pull(url))
        if predicate(result):
            return result
    raise AssertionError([values(message, "Topic") for message in result])


def verify_presets_and_events():
    props = event_call(EVENT, "GetEventProperties")
    assert props.find(f".//{{{OSRV}}}PTZ/Movement") is not None
    assert props.find(".//{http://www.onvif.org/ver10/topics}PTZController/PTZPresetTours/Configuration") is not None
    movement = subscribe("topic:PTZ/Movement", OSRV)
    accessory = subscribe("topic:PTZ/Auxiliary", OSRV)
    reached = subscribe("topic:PTZController/PTZPresets/Reached")
    configuration = subscribe("topic:PTZController/PTZPresetTours/Configuration")
    subscriptions = (movement, accessory, reached, configuration)
    try:
        assert pull(movement)[0].find(f".//{{{T}}}Message").get("PropertyOperation") == "Initialized"
        ptz("AbsoluteMove", MAIN, vector("Position", (0, 0), 0))
        wait_position((0, 0, 0))
        preset = values(ptz("SetPreset", MAIN, xml("PresetName", "Origin")), "PresetToken")[0]
        ptz("SetHomePosition", MAIN)
        ptz("AbsoluteMove", MAIN, vector("Position", (.5, .25), .25))
        fault(ptz("SendAuxiliaryCommand", MAIN, xml("AuxiliaryData", "osrv:Heater|On"), 400),
              "Sender", "InvalidArgVal", "AuxiliaryDataNotSupported")
        ptz("SendAuxiliaryCommand", MAIN, xml("AuxiliaryData", "tt:IRLamp|Auto"))
        assert "Auto" in [item.get("Value") for msg in pull(accessory) for item in msg.findall(f".//{{{T}}}SimpleItem")]
        for command in ("osrv:Heater|On", "osrv:Heater|Off"):
            assert values(ptz("SendAuxiliaryCommand", SECOND, xml("AuxiliaryData", command)),
                          "AuxiliaryResponse") == [command]
        wait_position((.5, .25, .25))
        assert get_messages(movement, lambda messages: len(messages) >= 2)
        ptz("GotoPreset", MAIN, xml("PresetToken", preset))
        wait_position((0, 0, 0))
        message, = pull(reached)
        assert preset in [item.get("Value") for item in message.findall(f".//{{{T}}}SimpleItem")]
        token = values(ptz("CreatePresetTour"), "PresetTourToken")[0]
        ptz("GetPresetTourOptions", MAIN, xml("PresetTourToken", token))
        ptz("GetPresetTour", MAIN, xml("PresetTourToken", token))
        assert not ptz("GetPresetTours", SIBLING).findall(f".//{{{NS}}}PresetTour")
        assert [item.get("token") for item in ptz("GetPresetTours").findall(f".//{{{NS}}}PresetTour")] == [token]
        tour = (f'<t:PresetTour xmlns:tt="{T}" token="{token}"><tt:Name>Test tour</tt:Name>'
                '<tt:Status><tt:State>Paused</tt:State></tt:Status><tt:AutoStart>false</tt:AutoStart>'
                '<tt:StartingCondition><tt:RecurringTime>1</tt:RecurringTime>'
                '<tt:Direction>Backward</tt:Direction></tt:StartingCondition>'
                f'<tt:TourSpot><tt:PresetDetail><tt:PresetToken>{preset}</tt:PresetToken></tt:PresetDetail>'
                '<tt:StayTime>PT0.1S</tt:StayTime></tt:TourSpot>'
                '<tt:TourSpot><tt:PresetDetail><tt:Home>true</tt:Home></tt:PresetDetail></tt:TourSpot>'
                '<tt:TourSpot><tt:PresetDetail><tt:PTZPosition><tt:PanTilt x=".2" y="0"/>'
                '</tt:PTZPosition></tt:PresetDetail><tt:StayTime>PT2S</tt:StayTime></tt:TourSpot></t:PresetTour>')
        ptz("ModifyPresetTour", MAIN, tour)
        fault(ptz("GetPresetTour", SIBLING, xml("PresetTourToken", token), 400),
              "Sender", "InvalidArgVal", "NoToken")
        args = xml("PresetTourToken", token)
        ptz("OperatePresetTour", MAIN, args + xml("Operation", "Start"))
        ptz("OperatePresetTour", MAIN, args + xml("Operation", "Pause"))
        assert values(ptz("GetPresetTour", MAIN, args), "State") == ["Paused"]
        event_call(configuration, "SetSynchronizationPoint")
        messages = get_messages(configuration, lambda messages: any(
            message.find(f".//{{{T}}}Message").get("PropertyOperation") == "Initialized"
            and values(message, "State") == ["Paused"] for message in messages))
        assert any(message.find(f".//{{{T}}}PresetTour") is not None for message in messages)
        ptz("OperatePresetTour", MAIN, args + xml("Operation", "Start"))
        ptz("OperatePresetTour", MAIN, args + xml("Operation", "Stop"))
        ptz("AbsoluteMove", MAIN, vector("Position", (.3, -.3), .2))
        wait_position((.3, -.3, .2))
        return preset, token
    finally:
        for subscription in subscriptions:
            event_call(subscription, "Unsubscribe")


def verify_roles(binary, config):
    path = config / "common.config"
    document = json.loads(path.read_text())
    document["authentication"] = "ws-security"
    path.write_text(json.dumps(document))
    users = {"users": [{"login": role, "password": f"ptz-test-{role}", "type": role, "enabled": True}
                       for role in ("administrator", "operator", "user")]}
    (config / "users.config").write_text(json.dumps(users))

    def invoke(role, operation, arguments=""):
        security = username_token(role, f"ptz-test-{role}")
        request = envelope(f"<d:{operation}><d:ProfileToken>{MAIN}</d:ProfileToken>"
                           f"{arguments}</d:{operation}>", NS, security)
        return auth_call(request, "/onvif/ptz_service")

    with running(binary, config):
        assert invoke("user", "GetStatus")[0] == 200
        code, _, data = invoke("user", "AbsoluteMove", vector("Position", (.25, 0)).replace("<t:Position", "<d:Position").replace("</t:Position", "</d:Position"))
        assert code == 400
        assert values(ET.fromstring(data), "Value")[-1] == "ter:NotAuthorized"
        assert invoke("operator", "GetStatus")[0] == 200
        assert invoke("operator", "Stop")[0] == 200


def run_network(binary, directory):
    config = directory / "network"
    shutil.copytree(ROOT / "server_configs", config)
    path = config / "common.config"
    document = json.loads(path.read_text())
    document["authentication"] = "none"
    path.write_text(json.dumps(document))
    with running(binary, config):
        subprocess.run([sys.executable, str(ROOT / "unit_tests/network_smoke.py"),
                        "--host", "127.0.0.1", "--advertised-ip", "127.0.0.1",
                        "--multicast-interface", "127.0.0.1"], check=True)
        subprocess.run([sys.executable, str(ROOT / "unit_tests/event_delivery_smoke.py")], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    parser.add_argument("--contract", type=Path)
    parser.add_argument("--network-smoke", action="store_true")
    args = parser.parse_args()
    if args.contract:
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_service_schema

        SCHEMAS["ptz"] = load_service_schema(args.contract, "wsdl/ver20/ptz/wsdl/ptz.wsdl", release="26.06")

    with tempfile.TemporaryDirectory(prefix="osrv-ptz-") as tmp:
        config = configure(Path(tmp))
        with running(args.binary.resolve(), config):
            verify_inventory()
            verify_associations_and_motion()
            preset, tour = verify_presets_and_events()
        event_path = config / "event.config"
        event_config = json.loads(event_path.read_text())
        event_config["GetEventProperties"]["ReadResponseFromFile"] = True
        event_path.write_text(json.dumps(event_config))
        with running(args.binary.resolve(), config):
            props = event_call(EVENT, "GetEventProperties")
            assert props.find(f".//{{{OSRV}}}PTZ/Movement") is not None
            wait_position((.3, -.3, .2))
            assert values(ptz("GetConfiguration", None, xml("PTZConfigurationToken", CONFIG)),
                          "DefaultPTZTimeout") == ["PT1.5S"]
            assert values(ptz("GetPresetTour", MAIN, xml("PresetTourToken", tour)), "State") == ["Idle"]
            ptz("GotoPreset", MAIN, xml("PresetToken", preset))
            wait_position((0, 0, 0))
            ptz("RemovePresetTour", MAIN, xml("PresetTourToken", tour))
            ptz("RemovePreset", MAIN, xml("PresetToken", preset))
        verify_roles(args.binary.resolve(), config)
        print("PASS PTZ SOAP, Media and Media2 associations, two independent nodes, PullPoint and restart")
        if args.network_smoke:
            run_network(args.binary.resolve(), Path(tmp))


if __name__ == "__main__":
    main()
