#!/usr/bin/env python3
"""Exercise Media2 and WebUI OSD options, authorization and shared persistence."""

import argparse
from copy import deepcopy
import json
from pathlib import Path
import tempfile
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import Request
import xml.etree.ElementTree as ET
from urllib.request import urlopen
from xml.sax.saxutils import escape

from authentication_smoke import call as authenticated_call, check_not_authorized, envelope, token
from admin_session import urlopen as admin_urlopen
from https_smoke import values
from media_profile_lifecycle_smoke import call, fault, operation_node, running
from ptz_smoke import configure
from rtsp_http_smoke import NAMESPACES, ROOT, SCHEMAS

MEDIA2 = "media2"
TR2 = NAMESPACES[MEDIA2]
TT = "http://www.onvif.org/ver10/schema"
EXT = "urn:osrv:osd:1"
RGB = "http://www.onvif.org/ver10/colorspace/RGB"
SOURCE = "VideoSrcConfigToken0"
OTHER = SOURCE + "_1"
UNUSED = "UnusedVideoSourceConfig"
ADMIN = "http://127.0.0.1:8080/admin/"


def admin_request(path, command=None, *, expected=200, session=True, origin=None):
    headers = {"Content-Type": "application/json", "X-ONVIF-Admin": "osd"} if command is not None else {}
    if origin:
        headers["Origin"] = origin
    data = json.dumps(command).encode() if command is not None else None
    request = Request(ADMIN + "api/" + path, data=data, headers=headers)
    try:
        with (admin_urlopen if session else urlopen)(request, timeout=15) as response:
            assert response.status == expected, (response.status, expected)
            return json.load(response)
    except HTTPError as error:
        assert error.code == expected, (error.code, expected, error.read())
        with error:
            return json.load(error)


def admin_source(source=SOURCE):
    return admin_request("osd?" + urlencode({"source": source}))


def admin_change(state, action, *, expected=200, **values):
    return admin_request("osd", {"action": action, "source": state["source"], "revision": state["revision"], **values},
                         expected=expected)


def admin_overlay(**values):
    return dict({
        "position": "Custom", "x": 0, "y": .5, "textType": "Plain", "text": "",
        "fields": ["Stream"], "family": "DejaVu Sans", "fontSize": 32,
        "foreground": {"red": 255, "green": 255, "blue": 255, "transparency": 0},
        "background": {"red": 255, "green": 0, "blue": 0, "transparency": 32},
    }, **values)


def element(name, value):
    return f"<t:{name}>{escape(value)}</t:{name}>"


def osd_call(operation, body="", expected=200):
    return call(MEDIA2, operation, body, expected)


def options(source=SOURCE):
    response = osd_call("GetOSDOptions", element("ConfigurationToken", source))
    return operation_node(response, MEDIA2, "OSDOptions")


def osds(*, source=None, token=None):
    query = element("OSDToken", token) if token is not None else ""
    if source is not None:
        query += element("ConfigurationToken", source)
    return osd_call("GetOSDs", query).findall(f".//{{{TR2}}}OSDs")


def payload(source=SOURCE, *, label="A <literal> & text", fields=(), image=None, position="Custom", x=0, y=0.5):
    extra = f'<tt:Pos x="{x}" y="{y}"/>' if position == "Custom" else ""
    result = (f'<t:OSD xmlns:tt="{TT}" xmlns:osd="{EXT}" token="client-supplied">'
              f'<tt:VideoSourceConfigurationToken>{escape(source)}</tt:VideoSourceConfigurationToken>'
              f'<tt:Type>{"Image" if image else "Text"}</tt:Type>'
              f'<tt:Position><tt:Type>{position}</tt:Type>{extra}</tt:Position>')
    if image:
        return result + f"<tt:Image><tt:ImgPath>{escape(image)}</tt:ImgPath></tt:Image></t:OSD>"
    dynamic = ""
    if fields:
        fields = "".join(f"<osd:Field>{field}</osd:Field>" for field in fields)
        dynamic = f"<tt:Extension><osd:FontFamily>DejaVu Sans</osd:FontFamily><osd:Fields>{fields}</osd:Fields></tt:Extension>"
    return (result + '<tt:TextString><tt:Type>Plain</tt:Type><tt:FontSize>32</tt:FontSize>'
            f'<tt:FontColor Transparent="0"><tt:Color X="255" Y="255" Z="255" Colorspace="{RGB}"/></tt:FontColor>'
            f'<tt:BackgroundColor Transparent="32"><tt:Color X="255" Y="0" Z="0" Colorspace="{RGB}"/></tt:BackgroundColor>'
            f'<tt:PlainText>{escape(label)}</tt:PlainText>{dynamic}</tt:TextString></t:OSD>')


def create_osd(**kwargs):
    response = osd_call("CreateOSD", payload(**kwargs))
    return operation_node(response, MEDIA2, "OSDToken").text


def update_osd(node, expected=200):
    node = deepcopy(node)
    node.tag = f"{{{TR2}}}OSD"
    return osd_call("SetOSD", ET.tostring(node, encoding="unicode"), expected)


def delete_osd(identifier):
    osd_call("DeleteOSD", element("OSDToken", identifier))


def soap_contract(config):
    direct = operation_node(osd_call("GetServiceCapabilities"), MEDIA2, "Capabilities")
    device = operation_node(call("device", "GetServices", element("IncludeCapability", "true")), MEDIA2, "Capabilities")
    assert ET.tostring(direct) == ET.tostring(device)
    assert direct.get("OSD") == "true" and direct.get("TemporaryOSDText") == "false"
    available = options()
    assert [entry.text for entry in available.findall(f"{{{TT}}}Type")] == ["Text", "Image"]
    assert values(available, "PositionOption") == ["UpperLeft", "UpperRight", "LowerLeft", "LowerRight", "Custom"]
    assert available.find(f"{{{TT}}}ImageOption").get("FormatsSupported") is None
    image, = values(available, "ImagePath")
    with urlopen(image, timeout=5) as response:
        assert response.headers["Content-Type"] == "image/png" and response.read(8) == b"\x89PNG\r\n\x1a\n"

    assert len(osds()) == len(osds(source=SOURCE)) == 3 and not osds(source=OTHER)
    identifier = create_osd(fields=("Channel", "Stream"))
    assert identifier != "client-supplied"
    overlay, = osds(source="ignored-when-OSD-token-present", token=identifier)
    assert overlay.tag == f"{{{TR2}}}OSDs" and values(overlay, "Field") == ["Channel", "Stream"]
    assert values(overlay, "FontFamily") == ["DejaVu Sans"]
    assert values(overlay, "PlainText") == ["A <literal> & text"]
    text = overlay.find(f"{{{TT}}}TextString")
    extension = text.find(f"{{{TT}}}Extension")
    text.remove(extension)
    text.find(f"{{{TT}}}FontSize").text = "40"
    update_osd(overlay)
    updated, = osds(token=identifier)
    assert values(updated, "Field") == ["Channel", "Stream"] and values(updated, "FontSize") == ["40"]
    text = updated.find(f"{{{TT}}}TextString")
    text.find(f".//{{{EXT}}}Fields").clear()
    update_osd(updated)
    assert not values(osds(token=identifier)[0], "Field")

    for operation, query in (
        ("GetOSDOptions", ""), ("GetOSDOptions", element("ConfigurationToken", "unknown")),
        ("GetOSDs", element("OSDToken", "unknown")), ("DeleteOSD", ""),
        ("DeleteOSD", element("OSDToken", "unknown")), ("SetOSD", payload()),
        ("CreateOSD", payload(source="unknown")),
    ):
        fault(osd_call(operation, query, expected=400), "Sender", "InvalidArgVal", "NoConfig")
    for value in (payload(image=image + "-unknown"), payload().replace(">32<", ">97<"),
                  payload().replace(' y="0.5"', ' y="-1.5"')):
        fault(osd_call("CreateOSD", value, expected=500), "Receiver", "InvalidArgVal", "ConfigModify")
    updated.find(f"{{{TT}}}VideoSourceConfigurationToken").text = OTHER
    fault(update_osd(updated, expected=500), "Receiver", "InvalidArgVal", "ConfigModify")

    selected = create_osd(image=image)
    assert values(osds(token=selected)[0], "ImgPath") == [image]
    capacity = int(available.find(f"{{{TT}}}MaximumNumberOfOSDs").get("PlainText"))
    while sum(values(overlay, "Type")[-1:] == ["Plain"] for overlay in osds(source=SOURCE)) < capacity:
        create_osd()
    fault(osd_call("CreateOSD", payload(), expected=500), "Receiver", "Action", "MaxOSDs")
    alternate = create_osd(source=OTHER)
    assert len(osds(source=OTHER)) == 1
    delete_osd(alternate)

    state = config / "osd_state.json"
    bytes_before = state.read_bytes()
    state.unlink()
    state.mkdir()
    try:
        fault(osd_call("DeleteOSD", element("OSDToken", selected), expected=500),
              "Receiver", "InvalidArgVal", "ConfigModify")
        assert values(osds(token=selected)[0], "ImgPath") == [image]
    finally:
        state.rmdir()
        state.write_bytes(bytes_before)
    print("PASS Media2 capability parity, schema, OSD selectors, extensions and mutation faults")


def verify_access(binary, config):
    common = config / "common.config"
    original = common.read_text()
    common.write_text(json.dumps({**json.loads(original), "authentication": "ws-security"}))
    try:
        with running(binary, config):
            def as_user(operation, contents, login="u", password="u1"):
                body = f'<t:{operation} xmlns:t="{TR2}">{contents}</t:{operation}>'
                return authenticated_call(envelope(body, TR2, token(login, password)), "/onvif/media2_service")

            for operation, contents in (("GetOSDs", ""), ("GetOSDOptions", element("ConfigurationToken", SOURCE))):
                assert as_user(operation, contents)[0] == 200
            for operation, contents in (("CreateOSD", payload(source=OTHER)), ("SetOSD", payload()),
                                        ("DeleteOSD", element("OSDToken", "OSD1"))):
                check_not_authorized(as_user(operation, contents))
            status, _, response = as_user("CreateOSD", payload(source=OTHER), "o", "o1")
            assert status == 200
            identifier, = values(ET.fromstring(response), "OSDToken")
            assert as_user("DeleteOSD", element("OSDToken", identifier), "o", "o1")[0] == 200
    finally:
        common.write_text(original)
    print("PASS Media2 OSD READ_MEDIA and ACTUATE authorization")


def admin_contract(config):
    assert admin_request("osd", expected=401, session=False)["error"] == "AuthenticationRequired"
    assert admin_request("osd", {}, expected=401, session=False)["error"] == "AuthenticationRequired"
    assert admin_request("osd", {}, expected=403, origin="http://different.invalid")["code"] == "origin"
    channels = admin_request("osd")["channels"]
    sources = {source["token"]: source for channel in channels for source in channel["sources"]}
    assert len(channels) == 2 and len(sources[SOURCE]["profiles"]) == 2 and not sources[UNUSED]["profiles"]
    assert OTHER in sources and admin_request("osd?source=unknown", expected=404)["code"] == "not_found"
    assert admin_source(UNUSED)["overlays"] == []

    snapshot = admin_source()
    xml_options = options()
    available = snapshot["options"]
    assert available["positions"] == values(xml_options, "PositionOption")
    assert available["fields"] == values(xml_options, "Field")
    assert available["images"] == ["emulator-mark"]
    assert len(snapshot["overlays"]) == 3
    assert snapshot["usage"] == {"total": 3, "types": {"DateAndTime": 1, "Plain": 2}}

    identifier = admin_change(snapshot, "create", overlay=admin_overlay(text="Web <overlay> & text"))["token"]
    created, = osds(token=identifier)
    assert values(created, "PlainText") == ["Web <overlay> & text"]
    assert values(created, "Field") == ["Stream"]
    assert admin_change(snapshot, "delete", token=identifier, expected=409)["code"] == "conflict"
    assert admin_change(admin_source(OTHER), "delete", token=identifier, expected=404)["code"] == "not_found"

    current = admin_source()
    created.find(f".//{{{TT}}}PlainText").text = "SOAP edit"
    update_osd(created)
    assert admin_change(current, "update", token=identifier, overlay=admin_overlay(), expected=409)["code"] == "conflict"
    current = admin_source()
    assert any(row["token"] == identifier and row["text"] == "SOAP edit" for row in current["overlays"])
    assert admin_change(current, "update", token=identifier, overlay=admin_overlay(fontSize=500),
                        expected=422)["code"] == "settings"
    admin_change(current, "update", token=identifier,
                 overlay={"position": "UpperRight", "image": available["images"][0]})
    assert values(osds(token=identifier)[0], "ImgPath") == values(xml_options, "ImagePath")
    stored = config / "osd_state.json"
    assert any(row["token"] == identifier and row["image"] == available["images"][0]
               for row in json.loads(stored.read_text())["overlays"])

    current = admin_source()
    before = stored.read_bytes()
    stored.unlink()
    stored.mkdir()
    try:
        assert admin_change(current, "delete", token=identifier, expected=507)["code"] == "storage"
        assert admin_source() == current and len(osds(token=identifier)) == 1
    finally:
        stored.rmdir()
        stored.write_bytes(before)
    admin_change(current, "delete", token=identifier)
    assert all(row["token"] != identifier for row in admin_source()["overlays"])
    fault(osd_call("GetOSDs", element("OSDToken", identifier), expected=400), "Sender", "InvalidArgVal", "NoConfig")
    empty = admin_source(UNUSED)
    for _ in range(empty["options"]["limits"]["text"]):
        admin_change(admin_source(UNUSED), "create", overlay=admin_overlay())
    full = admin_source(UNUSED)
    assert admin_change(full, "create", overlay=admin_overlay(), expected=409)["code"] == "capacity"
    assert admin_source(UNUSED) == full
    for row in full["overlays"]:
        admin_change(admin_source(UNUSED), "delete", token=row["token"])
    print("PASS OSD administration API guards, options, updates in both directions, conflicts and persistence")


def add_unused_source(config):
    path = config / "channels.config"
    document = json.loads(path.read_text())
    sources = document["channels"][0]["media"]["VideoSource"]
    sources.append(dict(sources[0], token=UNUSED, Name="Unused video configuration"))
    path.write_text(json.dumps(document))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/main")
    parser.add_argument("--contract", type=Path, required=True)
    parser.add_argument("--browser", action="store_true", help="Run the Chromium editor checks")
    args = parser.parse_args()
    import sys
    sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
    from contract import load_schema, load_service_schema
    import rtsp_http_smoke
    SCHEMAS[MEDIA2] = load_service_schema(args.contract, "wsdl/ver20/media/wsdl/media.wsdl", "26.06")
    rtsp_http_smoke.FAULT_SCHEMA = load_schema(args.contract, resource_faults=True, release="26.06")
    binary = str(args.binary.resolve())
    with tempfile.TemporaryDirectory(prefix="osrv-osd-") as directory:
        config = configure(Path(directory))
        add_unused_source(config)
        with running(binary, config):
            admin_contract(config)
            soap_contract(config)
            saved = osds()
        verify_access(binary, config)
        with running(binary, config):
            assert [ET.tostring(item) for item in osds()] == [ET.tostring(item) for item in saved]
            for source in (SOURCE, OTHER, UNUSED):
                for overlay in admin_source(source)["overlays"]:
                    admin_change(admin_source(source), "delete", token=overlay["token"])
            assert not osds()
        path = config / "osd.config"
        path.write_text(json.dumps({**json.loads(path.read_text()), "assets": {}}))
        with running(binary, config):
            assert not osds()
            available = options()
            assert available.find(f"{{{TT}}}ImageOption") is None
            assert [entry.text for entry in available.findall(f"{{{TT}}}Type")] == ["Text"]
        print("PASS OSD readback across restart, persistent empty catalog and disabled images")
        if args.browser:
            from osd_browser import browser_contract
            browser_contract(binary)


if __name__ == "__main__":
    main()
