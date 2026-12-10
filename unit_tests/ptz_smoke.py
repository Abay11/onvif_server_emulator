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
import urllib.error
import urllib.request
from urllib.parse import urlencode
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape

from admin_session import urlopen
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


def soap_coordinates(position):
    pan_tilt = position.find(f"{{{T}}}PanTilt")
    zoom = position.find(f"{{{T}}}Zoom")
    return tuple(float(value) for value in (pan_tilt.get("x"), pan_tilt.get("y"), zoom.get("x")))


def status(profile=MAIN):
    response = ptz("GetStatus", profile)
    position = response.find(f".//{{{T}}}Position")
    movement = response.find(f".//{{{T}}}MoveStatus")
    return soap_coordinates(position), [item.text for item in movement]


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


def copy_configuration(directory):
    config = directory / "config"
    shutil.copytree(ROOT / "server_configs", config,
                    ignore=shutil.ignore_patterns("ptz_state.json", "recording_archive.json", "osd_state.json"))
    path = config / "common.config"
    common = json.loads(path.read_text())
    common["authentication"] = "none"
    common["recording"]["initialize_archive"] = False
    path.write_text(json.dumps(common))
    path = config / "discovery.config"
    discovery = json.loads(path.read_text())
    discovery["interface_ipv4"] = "127.0.0.1"
    path.write_text(json.dumps(discovery))
    return config


def configure(directory):
    config = copy_configuration(directory)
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
    document.pop("InitialState", None)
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
            assert web_request(profile, expected=404)["code"] == "target"
            assert web_request(profile, expected=404, action="capture-preset", name="Detached")["code"] == "target"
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


def web_request(profile=None, channel="Channel0", expected=200, **command):
    url = "http://127.0.0.1:8080/admin/api/ptz"
    body, headers = None, {}
    if command:
        body = json.dumps(dict(command, channel=channel, profile=profile)).encode()
        headers = {"Content-Type": "application/json", "X-ONVIF-Admin": "ptz"}
    elif profile:
        url += "?" + urlencode({"channel": channel, "profile": profile})
    try:
        response = urlopen(urllib.request.Request(url, body, headers), timeout=5)
    except urllib.error.HTTPError as error:
        response = error
    with response:
        payload = json.load(response)
        assert response.status == expected, payload
        return payload


def web_coordinates(position):
    return tuple(float(position[axis]) for axis in ("pan", "tilt", "zoom"))


def verify_initial_definitions(config):
    presets = {f"preset-{index}": (f"Preset {index}", (pan, 0, .2))
               for index, pan in enumerate((-.5, -.25, 0, .25, .5), 1)}
    tour_token = "tour-1"
    tour_args = xml("PresetTourToken", tour_token)
    settings = json.loads((config / "ptz.config").read_text())
    start = settings["Nodes"][0].get("StartingPosition", {"pan": 0, "tilt": 0, "zoom": 0})

    def check_soap_tour(tour):
        assert tour.get("token") == tour_token
        assert values(tour, "Name") == ["Sequential Tour"]
        assert values(tour, "State") == ["Idle"]
        assert values(tour, "AutoStart") == ["false"]
        assert values(tour, "Direction") == ["Forward"]
        assert values(tour, "RecurringTime") == ["1"]
        assert values(tour, "PresetToken") == list(presets)
        assert values(tour, "StayTime") == ["PT1S"] * len(presets)
        assert not values(tour, "Speed")

    for profile in (MAIN, SIBLING):
        web = web_request(profile)
        assert web["node"] == "PTZNodeToken_1"
        assert {item["token"]: (item["name"], web_coordinates(item["position"]))
                for item in web["presets"]} == presets
        assert web["status"]["tour"] == {"phase": "Idle"}
        assert web_coordinates(web["status"]["position"]) == web_coordinates(start)
        assert status(profile) == (web_coordinates(start), ["IDLE", "IDLE"])
        soap_presets = ptz("GetPresets", profile).findall(f".//{{{NS}}}Preset")
        assert {item.get("token"): (item.findtext(f"{{{T}}}Name"), soap_coordinates(item.find(f"{{{T}}}PTZPosition")))
                for item in soap_presets} == presets
        soap_tours = ptz("GetPresetTours", profile).findall(f".//{{{NS}}}PresetTour")
        if profile == SIBLING:
            assert web["tours"] == [] and soap_tours == []
            fault(ptz("GetPresetTour", profile, tour_args, 400), "Sender", "InvalidArgVal", "NoToken")
            continue
        web_tour, = web["tours"]
        assert (web_tour["token"], web_tour["name"]) == (tour_token, "Sequential Tour")
        assert (web_tour["automatic"], web_tour["backward"], web_tour["repeats"]) == ("false", "false", "1")
        assert [(spot["target"], spot["preset"], float(spot["stay"])) for spot in web_tour["spots"]] == [
            ("preset", token, 1) for token in presets]
        assert all("speed" not in spot for spot in web_tour["spots"])
        soap_tour, = soap_tours
        check_soap_tour(soap_tour)
        check_soap_tour(ptz("GetPresetTour", MAIN, tour_args).find(f".//{{{NS}}}PresetTour"))

    ptz("GotoPreset", MAIN, xml("PresetToken", "preset-5"))
    wait_position(presets["preset-5"][1], SIBLING)
    recall = web_request(MAIN)["status"]["recall"]
    assert (recall["token"], recall["outcome"]) == ("preset-5", "Reached")
    web_request(MAIN, action="operate-tour", token=tour_token, operation="Start")
    active = ptz("GetPresetTour", MAIN, tour_args)
    assert values(active, "State") == ["Touring"]
    assert values(active.find(f".//{{{T}}}CurrentTourSpot"), "PresetToken") == ["preset-1"]

    visits = []
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        sample = web_request(MAIN)["status"]
        progress = sample["tour"]
        if progress["phase"] == "Idle":
            break
        assert (progress["token"], progress["profile"]) == (tour_token, MAIN)
        if progress["phase"] == "Dwell":
            visit = (int(progress["spot"]), web_coordinates(sample["position"]))
            if not visits or visit != visits[-1]:
                visits.append(visit)
        time.sleep(.05)
    else:
        raise AssertionError(f"Sequential Tour did not return to idle after visits {visits}")
    assert visits == [(index, position) for index, (_, position) in enumerate(presets.values(), 1)]
    check_soap_tour(ptz("GetPresetTour", MAIN, tour_args).find(f".//{{{NS}}}PresetTour"))
    assert web_request(MAIN)["tours"] == [web_tour]


def verify_webui(soap_preset):
    channels = {row["token"]: row for row in web_request()["channels"]}
    assert {row["token"] for row in channels["Channel0"]["profiles"]} >= {MAIN, SIBLING}
    assert SECOND in {row["token"] for row in channels["Channel1"]["profiles"]}
    assert web_request(SECOND, expected=404)["code"] == "target"
    assert not web_request(SECOND, "Channel1")["presets"]

    def current(profile=SIBLING):
        return web_request(profile)

    assert soap_preset in {item["token"] for item in current()["presets"]}
    assert current()["tours"] == []
    result = web_request(SIBLING, action="capture-preset", name="WebUI position")
    assert result["status"] == "accepted"
    preset = next(item for item in result["view"]["presets"] if item["name"] == "WebUI position")
    assert preset["token"] in {item.get("token") for item in ptz("GetPresets").findall(f".//{{{NS}}}Preset")}
    ptz("SetPreset", MAIN, xml("PresetName", "Changed through SOAP") + xml("PresetToken", preset["token"]))
    assert web_request(SIBLING, expected=409, action="update-preset", token=preset["token"],
                       name="Stale", version=preset["version"])["code"] == "conflict"
    preset = next(item for item in current()["presets"] if item["token"] == preset["token"])
    web_request(SIBLING, action="update-preset", token=preset["token"], name="WebUI position", version=preset["version"])

    tour = {"name": "WebUI tour", "automatic": False, "backward": False, "repeats": 1, "duration": 12,
            "spots": [{"target": "position", "position": {"pan": -.3, "tilt": .3}, "speed": {"pan": .5}, "stay": 2},
                      {"target": "home", "stay": .1}, {"target": "preset", "preset": preset["token"], "stay": .1}]}
    invalid = dict(tour, spots=[{"target": "preset", "preset": "missing"}])
    web_request(SIBLING, expected=400, action="create-tour", **invalid)
    assert current()["tours"] == []
    web_request(SIBLING, action="create-tour", **tour)
    saved, = current()["tours"]
    args = xml("PresetTourToken", saved["token"])
    assert values(ptz("GetPresetTour", SIBLING, args), "Name") == ["WebUI tour"]
    assert values(ptz("GetPresetTour", SIBLING, args), "PresetToken") == [preset["token"]]
    ordered = [spot["target"] for spot in saved["spots"]]
    assert ordered == ["position", "home", "preset"]
    web_request(SIBLING, action="update-tour", token=saved["token"], version=saved["version"],
                **dict(tour, spots=[tour["spots"][0], tour["spots"][2], tour["spots"][1]]))
    assert [spot["target"] for spot in current()["tours"][0]["spots"]] == ["position", "preset", "home"]
    web_request(SIBLING, expected=409, action="remove-tour", token=saved["token"], version=saved["version"])
    preset = next(item for item in current()["presets"] if item["token"] == preset["token"])
    web_request(SIBLING, expected=409, action="remove-preset", token=preset["token"], version=preset["version"])

    web_request(SIBLING, action="operate-tour", token=saved["token"], operation="Start")
    live = current(MAIN)["status"]["tour"]
    assert live["profile"] == SIBLING and live["token"] == saved["token"]
    assert live["phase"] == "Travel" and live["spot"] == "1"
    web_request(SIBLING, action="operate-tour", token=saved["token"], operation="Pause")
    assert current(MAIN)["status"]["tour"]["phase"] == "Paused"
    web_request(SIBLING, action="operate-tour", token=saved["token"], operation="Resume")
    web_request(SIBLING, action="operate-tour", token=saved["token"], operation="Stop")
    assert current(MAIN)["status"]["tour"]["phase"] == "Idle"
    ptz("OperatePresetTour", SIBLING, args + xml("Operation", "Start"))
    assert current(MAIN)["status"]["tour"]["profile"] == SIBLING
    ptz("OperatePresetTour", SIBLING, args + xml("Operation", "Stop"))
    web_request(MAIN, action="recall-preset", token=preset["token"])
    wait_position((.3, -.3, .2))
    assert current(MAIN)["status"]["recall"]["outcome"] == "Reached"
    web_request(MAIN, action="auxiliary", command="tt:WashingProcedure|On")
    wash = current(MAIN)["status"]
    assert wash["washing"] == "true" and wash["accessories"]["tt:Washer"] == "On"
    assert web_request(SECOND, "Channel1")["status"]["washing"] == "false"
    deadline = time.monotonic() + 5
    while current(MAIN)["status"]["washing"] == "true":
        assert time.monotonic() < deadline
        time.sleep(.1)
    wash = current(MAIN)["status"]
    assert wash["accessories"]["tt:Wiper"] == "Off" and wash["auxiliaryCommand"] == "tt:WashingProcedure|On"
    web_request(MAIN, action="auxiliary", command="tt:WashingProcedure|On")
    return preset["token"], saved["token"]


def verify_webui_restart(preset, tour):
    state = web_request(SIBLING)
    assert state["status"]["washing"] == "false"
    assert not state["status"]["auxiliaryCommand"]
    assert "recall" not in state["status"]
    assert state["status"]["tour"]["phase"] == "Idle"
    assert tuple(float(state["status"]["position"][axis]) for axis in ("pan", "tilt", "zoom")) == (.3, -.3, .2)
    assert tour in {item["token"] for item in state["tours"]}
    assert tour not in {item["token"] for item in web_request(MAIN)["tours"]}
    assert preset in {item["token"] for item in state["presets"]}
    assert not web_request(SECOND, "Channel1")["presets"]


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
        pristine = copy_configuration(Path(tmp) / "pristine")
        assert not (pristine / "ptz_state.json").exists()
        with running(args.binary.resolve(), pristine):
            verify_initial_definitions(pristine)
        print("PASS bundled PTZ presets, main-stream tour, and all five ordered visits")

        config = configure(Path(tmp) / "custom")
        with running(args.binary.resolve(), config):
            verify_inventory()
            verify_associations_and_motion()
            preset, tour = verify_presets_and_events()
            web_preset, web_tour = verify_webui(preset)
        event_path = config / "event.config"
        event_config = json.loads(event_path.read_text())
        event_config["GetEventProperties"]["ReadResponseFromFile"] = True
        event_path.write_text(json.dumps(event_config))
        with running(args.binary.resolve(), config):
            verify_webui_restart(web_preset, web_tour)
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
        print("PASS PTZ WebUI and SOAP, Media and Media2 associations, two independent nodes, PullPoint and restart")
        if args.network_smoke:
            run_network(args.binary.resolve(), Path(tmp))


if __name__ == "__main__":
    main()
