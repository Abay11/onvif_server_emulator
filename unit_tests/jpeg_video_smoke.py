#!/usr/bin/env python3
"""Check JPEG encoder SOAP, live sharing, file inputs, and converted archive replay."""

import argparse
from contextlib import contextmanager
from copy import deepcopy
from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch
import xml.etree.ElementTree as ET
from urllib.parse import urlsplit
from zoneinfo import ZoneInfo

from authentication_smoke import call as authenticated_call, check_not_authorized, envelope, token
from media_profile_lifecycle_smoke import call, fault, operation_node, profile, running, uri
from network_smoke import Rtsp, jpeg_payload_type, jpeg_rtp
from rtsp_backchannel_smoke import clone_channel
from rtsp_http_smoke import NAMESPACES, ROOT, SCHEMAS, setup, stream
from https_smoke import values

CATALOGS = ("VideoEncoder", "VideoEncoderConfigurations")
TT = "http://www.onvif.org/ver10/schema"
MAIN = "ProfileToken0"
ENCODER = "VideoEncoderToken0"
RESOLUTION = (1280, 720)
NAMESPACES["search"] = "http://www.onvif.org/ver10/search/wsdl"


def write_json(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")


def selectors(config=None, profile=None):
    return ((f"<t:ConfigurationToken>{config}</t:ConfigurationToken>" if config else "") +
            (f"<t:ProfileToken>{profile}</t:ProfileToken>" if profile else ""))


def describe_encoder(service):
    operation = "GetVideoEncoderConfiguration" if service == "media" else "GetVideoEncoderConfigurations"
    result = call(service, operation, selectors(ENCODER))
    field = "Configuration" if service == "media" else "Configurations"
    return operation_node(result, service, field)


def update_xml(service, config):
    config.tag = f"{{{NAMESPACES[service]}}}Configuration"
    force = (f'<t:ForcePersistence xmlns:t="{NAMESPACES[service]}">true</t:ForcePersistence>'
             if service == "media" else "")
    return ET.tostring(config, encoding="unicode") + force


def soap_contract(config):
    original = (config / "channels.config").read_bytes()
    options = "GetVideoEncoderConfigurationOptions"
    for service in ("media", "media2"):
        node = describe_encoder(service)
        assert node.get("token") == ENCODER
        assert values(node, "Encoding") == ["JPEG"], ET.tostring(node)
        assert (int(values(node, "Width")[0]), int(values(node, "Height")[0])) == RESOLUTION
        assert not values(node, "RateControl") and "GovLength" not in node.attrib
        operation = "GetCompatibleVideoEncoderConfigurations" if service == "media" else "GetVideoEncoderConfigurations"
        compatible = call(service, operation, selectors(profile=MAIN))
        assert {n.get("token") for n in compatible.iter() if n.get("token")} == {ENCODER, "VideoEncoderToken1"}
        assert values(profile(service, MAIN), "Encoding")[0] == "JPEG"

        for query in (selectors(ENCODER), selectors(profile=MAIN), selectors(ENCODER, MAIN)):
            result = call(service, options, query)
            assert values(result, "Width") == ["1280"] and values(result, "Height") == ["720"]
            if service == "media":
                assert len(values(result, "JPEG")) == 1
                assert values(result, "Min") == ["5", "15", "1"]
            else:
                option = operation_node(result, service, "Options")
                assert values(result, "Encoding") == ["JPEG"]
                assert option.get("FrameRatesSupported") == "15"
                assert values(option, "Min") == ["5", "0"]
        for query, code in ((selectors("unknown"), "NoConfig"), (selectors(profile="unknown"), "NoProfile"),
                            (selectors(ENCODER + "_1", MAIN),
                             "NoConfig" if service == "media" else "IncompatibleConfiguration")):
            fault(call(service, options, query, expected=400), "Sender", "InvalidArgVal", code)

        operation = "SetVideoEncoderConfiguration"
        call(service, operation, update_xml(service, deepcopy(node)))
        for change in ("encoding", "rate", "resolution", "quality", "token"):
            modified = deepcopy(node)
            if change == "encoding":
                modified.find(f"{{{TT}}}Encoding").text = "H264"
            elif change == "rate":
                rate = ET.Element(f"{{{TT}}}RateControl")
                ET.SubElement(rate, f"{{{TT}}}FrameRateLimit").text = "0"
                if service == "media":
                    ET.SubElement(rate, f"{{{TT}}}EncodingInterval").text = "1"
                ET.SubElement(rate, f"{{{TT}}}BitrateLimit").text = "512"
                modified.insert(5 if service == "media" else 4, rate)
            elif change == "resolution":
                modified.find(f".//{{{TT}}}Width").text = "641"
            elif change == "quality":
                modified.find(f"{{{TT}}}Quality").text = "11"
            else:
                modified.set("token", "unknown")
            result = call(service, operation, update_xml(service, modified), expected=400)
            fault(result, "Sender", "InvalidArgVal", "NoConfig" if change == "token" else "ConfigModify")
        if service == "media":
            low_token = "VideoEncoderToken1"
            low = operation_node(call(service, "GetVideoEncoderConfiguration", selectors(low_token)),
                                 service, "Configuration")
            assert values(low, "Quality") == ["7.5"]
            advertised = call(service, options, selectors(low_token))
            assert values(advertised, "Min")[0] == "8"
        assert ET.tostring(describe_encoder(service)) == ET.tostring(node), service
        assert (config / "channels.config").read_bytes() == original
    print("PASS Media and Media2 JPEG readback, options, selectors, no-op writes and rejected settings")


@contextmanager
def video_packets(address, expected_tracks):
    client = Rtsp("127.0.0.1", 8554)
    try:
        _, sdp = client.request("DESCRIBE", address, "Accept: application/sdp\r\n")
        tracks = re.findall(rb"^m=(\w+)", sdp, re.M)
        assert tracks == expected_tracks, sdp
        pay = jpeg_payload_type(sdp)
        control = re.findall(rb"^a=control:(.+)\r?$", sdp, re.M)
        track = next(item.decode().strip() for item in control if item.strip() != b"*")
        track = track if "://" in track else f"{address}/{track}"
        response, _ = client.request("SETUP", track, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n")
        session = re.search(r"Session:\s*([^;\r\n]+)", response, re.I).group(1)
        client.request("PLAY", address, f"Session: {session}\r\n")

        def packets():
            while True:
                channel, packet = client.interleaved()
                if channel == 0:
                    yield packet
        yield pay, packets()
        client.request("TEARDOWN", address, f"Session: {session}\r\n")
    finally:
        client.socket.close()


def jpeg_frames(packets, payload, resolution):
    frame = []
    for packet in packets:
        fragment, _ = jpeg_rtp(packet, payload, resolution)
        if fragment == 0:
            frame = []
        if fragment == 0 or frame:
            frame.append(packet)
            if packet[1] & 128:
                yield frame
                frame = []


def decode(frame, payload, full=False):
    import gi
    gi.require_version("Gst", "1.0")
    from gi.repository import Gst
    Gst.init(None)
    pipeline = Gst.parse_launch(f"appsrc name=input format=time caps=application/x-rtp,media=video,"
                                f"clock-rate=90000,encoding-name=JPEG,payload={payload} ! "
                                "rtpjpegdepay ! jpegdec ! videoconvert ! video/x-raw,format=RGB ! appsink name=output")
    pipeline.set_state(Gst.State.PLAYING)
    try:
        source = pipeline.get_by_name("input")
        for packet in frame:
            source.emit("push-buffer", Gst.Buffer.new_wrapped(packet))
        source.emit("end-of-stream")
        sample = pipeline.get_by_name("output").emit("try-pull-sample", 3 * Gst.SECOND)
        assert sample, "RTP/JPEG frame did not decode"
        info = sample.get_caps().get_structure(0)
        buffer = sample.get_buffer()
        return (info.get_value("width"), info.get_value("height")), buffer.extract_dup(
            0, buffer.get_size() if full else 3)
    finally:
        pipeline.set_state(Gst.State.NULL)


def check_live(config):
    address = {token: uri("media", token) for token in (MAIN, "ProfileToken1", "Shared")}
    with video_packets(address[MAIN], [b"video", b"audio", b"application"]) as (pay, packets):
        frames = jpeg_frames(packets, pay, RESOLUTION)
        assert decode(next(frames), pay)[0] == RESOLUTION
        with video_packets(address["Shared"], [b"video"]) as (share_pay, share_packets):
            shared = jpeg_frames(share_packets, share_pay, RESOLUTION)
            assert decode(next(shared), share_pay)[0] == RESOLUTION
            assert (config.parent / "server.log").read_text().count("Created live video producer") == 1
            with video_packets(address["ProfileToken1"], [b"video"]) as (low_pay, low_packets):
                resolution = (640, 480)
                assert decode(next(jpeg_frames(low_packets, low_pay, resolution)), low_pay)[0] == resolution
                assert "Created live video producer (2 active)" in (config.parent / "server.log").read_text()
        assert decode(next(frames), pay)[0] == RESOLUTION
    for alias, tracks in (("High", [b"video", b"audio"]), ("Low", [b"video"])):
        with video_packets(f"rtsp://127.0.0.1:8554/Live&{alias}Stream", tracks) as (pay, packets):
            resolution = (640, 320)
            assert decode(next(jpeg_frames(packets, pay, resolution)), pay)[0] == resolution
    print("PASS decodable JPEG profile and manual streams, track combinations and shared producer lifetime")


def crop(frame, width, left, top, size=(160, 48)):
    w, h = size
    return b"".join(frame[3 * (y * width + left):3 * (y * width + left + w)] for y in range(top, top + h))


def read_timestamp(pixels, size, *, red_panel=False, alphabet="0123456789-/:APM"):
    width, height = size
    if red_panel:
        # Find the colored live OSD panel and keep the area inside its edge.
        points = [(index % width, index // width)
                  for index, (r, g, b) in enumerate(zip(pixels[::3], pixels[1::3], pixels[2::3]))
                  if r > 165 and g < 85 and b < 85]
        if not points:
            return ""
        xs, ys = zip(*points)
        left, top = min(xs), min(ys)
        size = (max(xs) + 1 - left, max(ys) + 1 - top)
        pixels = crop(pixels, width, left, top, size)
        width, height = size
    # Isolate the white glyphs from the panel and give OCR a white margin.
    threshold = 150 if red_panel else 190
    foreground = bytes(0 if min(color) >= threshold else 255
                       for color in zip(pixels[::3], pixels[1::3], pixels[2::3]))
    border = b"\xff" * 10
    rows = [border + foreground[i:i + width] + border for i in range(0, len(foreground), width)]
    blank = b"\xff" * ((width + 20) * 10)
    document = f"P5\n{width + 20} {height + 20}\n255\n".encode() + blank + b"".join(rows) + blank
    command = ["tesseract", "stdin", "stdout", "--psm", "7"]
    if alphabet:
        command += ["-c", f"tessedit_char_whitelist={alphabet}"]
    result = subprocess.run(command,
                            input=document, capture_output=True, check=True, timeout=8)
    return "".join(result.stdout.decode().split())


def check_local_live_time(binary, directory):
    from media2_osd_smoke import SOURCE, admin_change, admin_overlay, admin_source

    config = directory / "config"
    fixture(config)
    # These two zones cover complementary UTC hours for a different calendar date.
    zone = "Pacific/Kiritimati" if datetime.now(timezone.utc).hour >= 10 else "Etc/GMT+12"
    local = ZoneInfo(zone)
    overlay = admin_overlay(position="UpperLeft", textType="DateAndTime",
                            dateFormat="dd/MM/yyyy", timeFormat="HH:mm:ss", fontSize=33,
                            background={"red": 235, "green": 0, "blue": 0, "transparency": 0})
    for inapplicable in ("x", "y", "text", "fields"):
        del overlay[inapplicable]
    write_json(config / "osd.config", {"assets": {}, "overlays": [{"source": SOURCE, **overlay}]})

    def observe(frames, payload, fmt, earliest, *, after=None):
        size = (420, 58)
        for _ in range(24):
            (width, _), pixels = decode(next(frames), payload, full=True)
            latest = int(time.time())
            actual = read_timestamp(crop(pixels, width, 4, 4, size), size, red_panel=True)
            for second in range(earliest, latest + 1):
                expected = datetime.fromtimestamp(second, local).strftime(fmt).replace(" ", "")
                if actual == expected and actual != after:
                    return actual
        raise AssertionError(f"Unexpected live OSD in {zone}: {actual!r}, expected format {fmt}")

    with patch.dict(os.environ, {"TZ": zone}):
        for file in (False, True):
            if file:
                common = config / "common.config"
                write_json(common, {**json.loads(common.read_text()),
                                   "fileStreaming": {"enabled": True, "filePath": str(config / "rs/snapshot.jpeg")}})
            with running(binary, config):
                for _ in range(50):
                    try:
                        with socket.create_connection(("127.0.0.1", 8554), timeout=.2):
                            break
                    except ConnectionRefusedError:
                        time.sleep(.05)
                else:
                    raise AssertionError("RTSP listener did not start")
                with video_packets("rtsp://127.0.0.1:8554/Live&HighStream", [b"video", b"audio"]) as (pay, packets):
                    observe(jpeg_frames(packets, pay, (640, 320)), pay, "%d/%m/%Y %H:%M:%S", int(time.time()) - 1)
                earliest = int(time.time())
                with video_packets(uri("media", MAIN), [b"video", b"audio", b"application"]) as (pay, packets):
                    frames = jpeg_frames(packets, pay, RESOLUTION)
                    initial = observe(frames, pay, "%d/%m/%Y %H:%M:%S", earliest)
                    observe(frames, pay, "%d/%m/%Y %H:%M:%S", earliest, after=initial)
                    if file:
                        for kind, fmt in (("Date", "%m/%d/%Y"), ("Time", "%I:%M:%S %p")):
                            state = admin_source()
                            admin_change(state, "update", token=state["overlays"][0]["token"],
                                         overlay={**overlay, "textType": kind, "dateFormat": "MM/dd/yyyy",
                                                  "timeFormat": "hh:mm:ss tt"})
                            observe(frames, pay, fmt, earliest)
    print("PASS local live OSD formats, advancing time, open-session edit, JPEG input and live alias")


def red_background(pixels):
    return sum(r > 160 and g < 95 and b < 95 for r, g, b in zip(pixels[::3], pixels[1::3], pixels[2::3])) > 400


def await_crop(frames, payload, region, predicate):
    for _ in range(90):
        frame = next(frames)
        (width, _), pixels = decode(frame, payload, full=True)
        result = crop(pixels, width, *region)
        if predicate(result):
            return result
    raise AssertionError(f"OSD region {region} did not reach the expected state")


def check_osd_regroup(config):
    from media2_osd_smoke import admin_change, admin_overlay, admin_source, create_osd, delete_osd, options
    log = config.parent / "server.log"
    region = (640, 180)
    address = {token: uri("media", token) for token in (MAIN, "Shared", "ProfileToken0_1")}
    with video_packets(address[MAIN], [b"video", b"audio", b"application"]) as (pay, packets):
        frames = jpeg_frames(packets, pay, RESOLUTION)
        before = await_crop(frames, pay, region, lambda _: True)
        with video_packets(address["Shared"], [b"video"]) as (shared_pay, shared_packets):
            shared = jpeg_frames(shared_packets, shared_pay, RESOLUTION)
            assert await_crop(shared, shared_pay, region, lambda _: True) == before
            initial_count = log.read_text().count("Created live video producer")
            with video_packets(address["ProfileToken0_1"], [b"video", b"audio", b"application"]) as (other_pay, other_packets):
                other = jpeg_frames(other_packets, other_pay, RESOLUTION)
                unaffected = await_crop(other, other_pay, region, lambda _: True)
                before_split = log.read_text().count("Created live video producer")
                assert before_split == initial_count + 1
                identifier = admin_change(admin_source(), "create", overlay=admin_overlay())["token"]
                main_label = await_crop(frames, pay, region, red_background)
                shared_label = await_crop(shared, shared_pay, region, red_background)
                assert main_label != shared_label, "Already open streams display the same stream number"
                assert await_crop(other, other_pay, region, lambda _: True) == unaffected
                assert log.read_text().count("Created live video producer") == before_split + 2
                delete_osd(identifier)
                assert await_crop(frames, pay, region, lambda pixels: pixels == before) == before
                assert await_crop(shared, shared_pay, region, lambda pixels: pixels == before) == before
                assert log.read_text().count("Created live video producer") == before_split + 3
            assert await_crop(frames, pay, region, lambda pixels: pixels == before) == before
        # The local image is visible and removable on this same RTP stream.
        image, = values(options(), "ImagePath")
        identifier = create_osd(image=image)
        changed = await_crop(frames, pay, region, lambda pixels: pixels != before)
        assert any(r > 220 and g > 170 and b < 180
                   for r, g, b in zip(changed[::3], changed[1::3], changed[2::3]))
        delete_osd(identifier)
        await_crop(frames, pay, region, lambda pixels: pixels == before)
    alias_resolution = (640, 320)
    alias_region = (240, 80)
    alias_base = "rtsp://127.0.0.1:8554/Live&"
    with video_packets(alias_base + "HighStream", [b"video", b"audio"]) as (high_pay, high_packets):
        high = jpeg_frames(high_packets, high_pay, alias_resolution)
        with video_packets(alias_base + "LowStream", [b"video"]) as (low_pay, low_packets):
            low = jpeg_frames(low_packets, low_pay, alias_resolution)
            identifier = create_osd(label="", fields=("Stream",), x=-.25)
            try:
                assert await_crop(high, high_pay, alias_region, red_background) != await_crop(
                    low, low_pay, alias_region, red_background)
            finally:
                delete_osd(identifier)
    print("PASS WebUI changes in open RTSP sessions, OSD producer split/rejoin, source isolation and local image")


def check_ptz_osd(binary, directory):
    from media2_osd_smoke import SOURCE, OTHER, osds
    from ptz_smoke import MAIN, SECOND, configure, ptz, status, vector, wait_position, web_request, xml

    config = configure(directory)
    seed = config / "osd.config"
    setup = json.loads(seed.read_text())
    setup["overlays"] = [
        {"source": SOURCE, "textType": "DateAndTime", "position": "UpperLeft"},
        {"source": SOURCE, "position": "LowerLeft", "fields": ["PtzCoordinates"]},
        {"source": OTHER, "position": "LowerLeft", "fields": ["PtzCoordinates"]},
        {"source": SOURCE, "position": "Custom", "x": 0, "y": .5, "fields": ["PtzOperation"],
         "fontSize": 32, "background": {"red": 255, "green": 0, "blue": 0, "transparency": 0}},
    ]
    write_json(seed, setup)
    settings = config / "ptz.config"
    ptz_settings = json.loads(settings.read_text())
    initial = json.loads((ROOT / "server_configs/ptz.config").read_text())["InitialState"]
    initial["tours"][0]["spots"][0]["stay"] = 4
    ptz_settings["InitialState"] = initial
    write_json(settings, ptz_settings)
    common = config / "common.config"
    frame = config / "solid.jpeg"
    subprocess.run(["gst-launch-1.0", "-q", "videotestsrc", "num-buffers=1", "pattern=blue", "!",
                    "video/x-raw,format=I420,width=160,height=80", "!", "jpegenc", "!", "filesink",
                    f"location={frame}"], check=True, timeout=10)
    write_json(common, {**json.loads(common.read_text()), "fileStreaming": {"enabled": True, "filePath": str(frame)}})
    with running(binary, config):
        assert len(osds(source=SOURCE)) == 3
        with video_packets(uri("media", MAIN), [b"video", b"audio", b"application"]) as (pay, packets):
            frames = jpeg_frames(packets, pay, RESOLUTION)
            date_region = (4, 4, (275, 34))
            date = await_crop(frames, pay, date_region, lambda _: True)
            assert any(r > 180 and g > 180 for r, g in zip(date[::3], date[1::3]))
            await_crop(frames, pay, date_region, lambda value: value != date)
            coordinates = (4, 674, (360, 42))
            operation_region = (640, 180, (350, 48))
            idle = await_crop(frames, pay, operation_region, lambda p: not red_background(p))
            before = await_crop(frames, pay, coordinates, lambda _: True)

            with video_packets(uri("media", SECOND), [b"video", b"audio", b"application"]) as (p2, packets2):
                frames2 = jpeg_frames(packets2, p2, RESOLUTION)
                unaffected = await_crop(frames2, p2, coordinates, lambda _: True)
                start, _ = status(SECOND)
                ptz("ContinuousMove", MAIN, vector("Velocity", (.2, .1), .1) + xml("Timeout", "PT4S"))
                moving = await_crop(frames, pay, operation_region, red_background)
                await_crop(frames, pay, coordinates, lambda value: value != before)
                assert status(SECOND)[0] == start
                assert await_crop(frames2, p2, coordinates, lambda _: True) == unaffected
                ptz("Stop", MAIN, xml("PanTilt", "true") + xml("Zoom", "true"))
                await_crop(frames, pay, operation_region, lambda value: value == idle)

            ptz("GotoPreset", MAIN, xml("PresetToken", "preset-1") + vector("Speed", (.15, .15), .15))
            recall = await_crop(frames, pay, operation_region, red_background)
            assert recall != moving
            ptz("Stop", MAIN, xml("PanTilt", "true") + xml("Zoom", "true"))
            await_crop(frames, pay, operation_region, lambda value: value == idle)
            ptz("AbsoluteMove", MAIN, vector("Position", (-.5, 0), .2))
            wait_position((-.5, 0, .2))
            tour = xml("PresetTourToken", "tour-1")
            ptz("OperatePresetTour", MAIN, tour + xml("Operation", "Start"))
            # A late part of the tour label lies beyond the shorter movement and recall labels.
            await_crop(frames, pay, (950, 180, (60, 48)), red_background)
            assert web_request(MAIN)["status"]["tour"]["phase"] == "Dwell"
            ptz("OperatePresetTour", MAIN, tour + xml("Operation", "Stop"))
            await_crop(frames, pay, operation_region, lambda value: value == idle)
    print("PASS file-backed date/time, independent PTZ coordinates, motion, preset recall and tour dwell in decoded frames")


def check_encoder_updates(binary, config):
    def assert_settings(resolution, quality, frame_rate):
        for service in ("media", "media2"):
            node = describe_encoder(service)
            assert values(node, "Encoding") == ["JPEG"]
            assert values(node, "Width") == [str(resolution[0])]
            assert values(node, "Height") == [str(resolution[1])]
            assert float(values(node, "Quality")[0]) == quality
        media = json.loads((config / "channels.config").read_text())["channels"][0]["media"]
        for catalog in CATALOGS:
            encoder = next(node for node in media[catalog] if node["token"] == ENCODER)
            assert tuple(map(int, (encoder["Resolution"]["Width"], encoder["Resolution"]["Height"]))) == resolution
            assert float(encoder["Quality"]) == quality
            assert int(encoder["RateControl"]["FrameRateLimit"]) == frame_rate
        with video_packets(uri("media", MAIN), [b"video", b"audio", b"application"]) as (pay, packets):
            frames = jpeg_frames(packets, pay, resolution)
            first, second = next(frames), next(frames)
            assert decode(first, pay)[0] == resolution
            timestamps = [int.from_bytes(frame[0][4:8], "big") for frame in (first, second)]
            delta = (timestamps[1] - timestamps[0]) % (1 << 32)
            assert abs(delta - 90000 // frame_rate) <= 1, delta

    with running(binary, config):
        generic = call("media", "GetVideoEncoderConfigurationOptions")
        assert values(generic, "Min")[0] == "5" and values(generic, "Max")[0] == "8"
        assert "640" in values(generic, "Width") and "480" in values(generic, "Height")
        legacy = describe_encoder("media")
        legacy.find(f".//{{{TT}}}Width").text = "640"
        legacy.find(f".//{{{TT}}}Height").text = "480"
        legacy.find(f"{{{TT}}}Quality").text = "6"
        call("media", "SetVideoEncoderConfiguration", update_xml("media", legacy))
        assert_settings((640, 480), 6, 15)

        modern = describe_encoder("media2")
        modern.find(f".//{{{TT}}}Width").text = "800"
        modern.find(f".//{{{TT}}}Height").text = "600"
        modern.find(f"{{{TT}}}Quality").text = "7.5"
        rate = ET.Element(f"{{{TT}}}RateControl")
        ET.SubElement(rate, f"{{{TT}}}FrameRateLimit").text = "20"
        ET.SubElement(rate, f"{{{TT}}}BitrateLimit").text = "512"
        modern.insert(4, rate)
        call("media2", "SetVideoEncoderConfiguration", update_xml("media2", modern))
        assert_settings((800, 600), 7.5, 20)

    with running(binary, config):
        assert_settings((800, 600), 7.5, 20)
    print("PASS advertised JPEG options are writable, persist in both catalogs and reach RTP across restart")


def check_file(binary, config):
    common = config / "common.config"
    settings = json.loads(common.read_text())
    for i, pattern in enumerate(("red", "blue")):
        subprocess.run(["gst-launch-1.0", "-q", "videotestsrc", "num-buffers=1", f"pattern={pattern}",
                        "!", "video/x-raw,format=I420,width=160,height=80", "!", "jpegenc", "!", "filesink",
                        f"location={config}/frame{i:02}.jpeg"], check=True, timeout=10)
    shutil.copyfile(config / "frame00.jpeg", config / "frame%still.jpeg")
    for name in ("frame00.jpeg", "frame%still.jpeg", "frame%02d.jpeg"):
        settings["fileStreaming"] = {"enabled": True, "filePath": str(config / name)}
        write_json(common, settings)
        with running(binary, config):
            with video_packets(uri("media", MAIN), [b"video", b"audio", b"application"]) as (pay, packets):
                frames = jpeg_frames(packets, pay, RESOLUTION)
                colors = set()
                for _ in range(8):
                    resolution, pixel = decode(next(frames), pay)
                    assert resolution == RESOLUTION
                    colors.add(max(range(3), key=pixel.__getitem__))
                assert colors == ({0, 2} if name == "frame%02d.jpeg" else {0}), colors
    subprocess.run(["gst-launch-1.0", "-q", "videotestsrc", "num-buffers=1", "!", "pngenc", "!", "filesink",
                    f"location={config}/other.jpeg"], check=True, timeout=10)
    subprocess.run(["gst-inspect-1.0", "pngdec"], stdout=subprocess.DEVNULL, check=True)
    settings["fileStreaming"]["filePath"] = str(config / "other.jpeg")
    write_json(common, settings)
    result = subprocess.run([binary, str(config)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
    assert result.returncode and b"File streaming requires a readable JPEG" in result.stdout, result.stdout
    print("PASS JPEG still and looping sequence input, unsupported input rejected with its decoder installed")
    settings["fileStreaming"] = {"enabled": False, "filePath": ""}
    write_json(common, settings)


def check_access(binary, config, encoders):
    common = config / "common.config"
    settings = json.loads(common.read_text())
    settings["authentication"] = "ws-security"
    write_json(common, settings)
    original = (config / "channels.config").read_bytes()
    with running(binary, config):
        for service in ("media", "media2"):
            path = f"/onvif/{service}_service"
            namespace = NAMESPACES[service]
            read = "<d:GetVideoEncoderConfigurations/>"
            assert authenticated_call(envelope(read, namespace, token("u", "u1")), path)[0] == 200
            update = f"<d:SetVideoEncoderConfiguration>{update_xml(service, encoders[service])}</d:SetVideoEncoderConfiguration>"
            check_not_authorized(authenticated_call(envelope(update, namespace, token("u", "u1")), path))
            assert authenticated_call(envelope(update, namespace, token("o", "o1")), path)[0] == 200
        search = "<d:GetMediaAttributes><d:Time>2024-01-02T00:00:00Z</d:Time></d:GetMediaAttributes>"
        path = "/onvif/search_service"
        check_not_authorized(authenticated_call(envelope(search, NAMESPACES["search"]), path))
        assert authenticated_call(envelope(search, NAMESPACES["search"], token("u", "u1")), path)[0] == 200
        assert (config / "channels.config").read_bytes() == original
    print("PASS video encoder and recording attributes access checks")
    settings["authentication"] = "none"
    write_json(common, settings)


def fixture(config):
    shutil.copytree(ROOT / "server_configs", config, ignore=shutil.ignore_patterns("osd_state.json"))
    common = config / "common.config"
    settings = json.loads(common.read_text())
    settings.update(authentication="none")
    write_json(common, settings)
    topology = config / "channels.config"
    document = json.loads(topology.read_text())
    local = document["channels"][0]
    other = clone_channel(local, 1)
    other["media"]["AudioOutput"][0]["OutputToken"] = "AudioOutput_Channel1"
    document["channels"].append(other)
    for kind in CATALOGS:
        local["media"][kind][1]["Quality"] = "7.5"
    main, low = local["media"]["MediaProfiles"]
    main["Metadata"] = "MetadataToken0"
    low.pop("Metadata", None)
    local["media"]["MediaProfiles"].append({
        "Name": "Shared video", "token": "Shared", "fixed": False,
        "VideoSource": main["VideoSource"], "VideoEncoder": main["VideoEncoder"], "PTZ": main["PTZ"]})
    write_json(topology, document)


def legacy_video(video):
    video["Encoding"] = "H264"
    video.update(GovLength=16, Profile="Main", GuaranteedFrameRate=False)
    video["RateControl"].update(FrameRateLimit=video["RateControl"]["FrameRateLimit"] + ".0",
                                ConstantBitRate=False, BitrateLimit=768)


def check_migration_and_replay(binary, original):
    destination = original.parent / "bundled"
    converter = ROOT / "scripts/convert_video_to_jpeg.py"
    subprocess.run([sys.executable, converter, ROOT / "server_configs", destination], check=True)
    subprocess.run([sys.executable, ROOT / "scripts/validate_configs.py", destination], check=True)

    backup = original.parent / "old"
    shutil.copytree(original, backup)
    device_path = backup / "device.config"
    device = json.loads(device_path.read_text())
    device["GetScopes"]["Profile"] = "Streaming"
    write_json(device_path, device)
    probe_path = backup / "responses" / "ProbeMatch.response"
    probe_path.write_text(probe_path.read_text().replace("<d:Scopes>", "<d:Scopes>onvif://www.onvif.org/Profile/Streaming "))
    channels_path = backup / "channels.config"
    channels = json.loads(channels_path.read_text())
    legacy_path = backup / "media_profiles.config"
    legacy = json.loads(legacy_path.read_text())
    for media in [legacy, *(channel["media"] for channel in channels["channels"])]:
        media["VideoEncoderConfigurationOptions2"] = [{"Encoding": "H264"}]
        for kind in CATALOGS:
            for video in media[kind]:
                legacy_video(video)
    # Older standalone catalogs could describe the secondary stream differently.
    legacy["VideoEncoder"][1]["Resolution"] = {"Width": "1280", "Height": "720"}
    write_json(legacy_path, legacy)
    local = channels["channels"][0]["media"]
    saved_video = deepcopy(local["VideoEncoder"][0])
    saved_video["Resolution"] = {"Width": "800", "Height": "600"}
    saved_video["Quality"] = "7.5"
    start = datetime(2024, 1, 2, tzinfo=timezone.utc)
    us = int(start.timestamp()) * 1_000_000
    spans = [{"start": us, "end": us+2_000_000}, {"start": us+5_000_000, "end": us+7_000_000}]
    recording_token = "previous-recording"
    archive = {"recordings": {"Channel0": {
        "token": recording_token, "job": "previous-job", "active": False,
        "source": {"profile": MAIN, "videoSource": "VideoSource0", "name": "Channel 1",
                   "address": "http://127.0.0.1:8080/onvif/device_service", "video": saved_video,
                   "audio": local["AudioEncoder"][0], "metadata": True},
        "intervals": spans,
    }}}
    archive_path = backup / "recording_archive.json"
    write_json(archive_path, archive)

    converted = original.parent / "converted"
    for width in ("1921", "2048"):
        local["VideoEncoder"][0]["Resolution"]["Width"] = width
        write_json(channels_path, channels)
        original_bytes = channels_path.read_bytes()
        denied = subprocess.run([sys.executable, converter, backup, converted], capture_output=True, text=True)
        assert denied.returncode and "/Resolution/Width" in denied.stderr and "multiple of 8" in denied.stderr
        assert not converted.exists() and channels_path.read_bytes() == original_bytes
    local["VideoEncoder"][0]["Resolution"]["Width"] = "1280"
    write_json(channels_path, channels)
    denied = subprocess.run([sys.executable, converter, backup, converted], capture_output=True, text=True)
    assert denied.returncode and "media_profiles.config/VideoEncoderToken1" in denied.stderr
    assert not converted.exists()
    legacy["VideoEncoder"][1]["Resolution"] = deepcopy(legacy["VideoEncoderConfigurations"][1]["Resolution"])
    write_json(legacy_path, legacy)
    subprocess.run([sys.executable, converter, backup, converted], check=True)
    assert json.loads(archive_path.read_text()) == archive
    assert "Profile" not in json.loads((converted / "device.config").read_text())["GetScopes"]
    assert "Profile/Streaming" not in (converted / "responses" / "ProbeMatch.response").read_text()
    for old, new in zip(channels["channels"], json.loads((converted / "channels.config").read_text())["channels"],
                        strict=True):
        assert old["token"] == new["token"] and old["media"]["MediaProfiles"] == new["media"]["MediaProfiles"]
        for kind in CATALOGS:
            for before, after in zip(old["media"][kind], new["media"][kind], strict=True):
                assert before["token"] == after["token"] and before["Resolution"] == after["Resolution"]
                assert before["Quality"] == after["Quality"] and after["Encoding"] == "JPEG"
                assert float(before["RateControl"]["FrameRateLimit"]) == float(after["RateControl"]["FrameRateLimit"])
                assert set(after["RateControl"]) == {"FrameRateLimit"} and "GovLength" not in after
    entries = json.loads((converted / archive_path.name).read_text())["recordings"]
    entry = entries["Channel0"]
    video = entry["source"].pop("video")
    expected = deepcopy(archive["recordings"]["Channel0"])
    expected["source"].pop("video")
    assert entry == expected
    assert (video["Encoding"], video["Resolution"], video["Quality"]) == ("JPEG", saved_video["Resolution"], "7.5")
    print("PASS offline conversion preserves catalogs, settings and archive identity and rejects incompatible dimensions")

    def frame_check(frame, payload):
        assert decode(frame, payload)[0] == (800, 600)

    for _ in range(2):
        with running(binary, converted):
            info = call("search", "GetRecordingInformation", f"<t:RecordingToken>{recording_token}</t:RecordingToken>")
            assert sorted(values(info, "TrackToken")) == ["Audio", "Metadata", "Video"]
            assert values(info, "RecordingToken") == [recording_token]
            assert [datetime.fromisoformat(value) for value in values(info, "EarliestRecording")] == [start]
            assert [datetime.fromisoformat(value) for value in values(info, "LatestRecording")] == [start + timedelta(seconds=7)]
            def attributes(time, tokens=""):
                return call("search", "GetMediaAttributes", tokens + f"<t:Time>{time}</t:Time>")

            selector = f"<t:RecordingTokens>{recording_token}</t:RecordingTokens>"
            for second, instant in ((0, "2024-01-02T00:00:00Z"), (5, "2024-01-02T03:00:05+03:00")):
                result = attributes(instant, selector)
                assert values(result, "RecordingToken") == [recording_token]
                attributes_by_track = {values(track, "TrackToken")[0]: track
                                       for track in result.iter(f"{{{TT}}}TrackAttributes")}
                assert set(attributes_by_track) == {"Video", "Audio", "Metadata"}
                video = attributes_by_track["Video"]
                assert values(video, "Width") == ["800"] and values(video, "Height") == ["600"]
                assert values(video, "Encoding") == ["JPEG"]
                assert values(attributes_by_track["Audio"], "Encoding") == ["G711"]
                assert values(video, "Framerate") == ["15"]
                for key, offset in (("From", second), ("Until", second + 2)):
                    assert [datetime.fromisoformat(value) for value in values(result, key)] == [
                        start + timedelta(seconds=offset)]
            assert values(attributes("2024-01-02T00:00:00Z"), "RecordingToken") == [recording_token]
            assert not values(attributes("2024-01-02T00:00:03Z", selector), "RecordingToken")
            unknown = "<t:RecordingTokens>unknown</t:RecordingTokens><t:Time>2024-01-02T00:00:00Z</t:Time>"
            fault(call("search", "GetMediaAttributes", unknown, expected=400), "Sender", "InvalidArgVal", "InvalidToken")
            replay = call("replay", "GetReplayUri", setup("HTTP") + f"<t:RecordingToken>{recording_token}</t:RecordingToken>")
            path = urlsplit(values(replay, "Uri")[0]).path
            assert path == f"/onvif/replay/{recording_token}"
            for second in (0, 5):
                stream("http", 8080, path, True, f"20240102T0000{second:02d}.000000Z", resolution=(800, 600),
                       frame_check=frame_check)
            stream("http", 8080, path, True, "20240102T000003.000000Z", resolution=(800, 600),
                   replay_end="20240102T000004.000000Z", expected_status=457)
    print("PASS converted archive replay decodes with UTC timestamps, preserved intervals and gap rejection after restart")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/main")
    parser.add_argument("--contract", type=Path, help="Prepared pinned ONVIF 26.06 schema cache")
    args = parser.parse_args()
    binary = str(args.binary.resolve())
    if args.contract:
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_schema, load_service_schema
        import rtsp_http_smoke
        paths = {"media": "ver10/media/wsdl/media.wsdl", "media2": "ver20/media/wsdl/media.wsdl",
                 "device": "ver10/device/wsdl/devicemgmt.wsdl", "search": "ver10/search.wsdl", "replay": "ver10/replay.wsdl"}
        for service, path in paths.items():
            SCHEMAS[service] = load_service_schema(args.contract, "wsdl/" + path, "26.06")
        rtsp_http_smoke.FAULT_SCHEMA = load_schema(args.contract, resource_faults=True, release="26.06")

    import gi
    gi.require_version("Gst", "1.0")
    from gi.repository import Gst
    Gst.init(None)

    with tempfile.TemporaryDirectory(prefix="osrv-jpeg-") as directory:
        config = Path(directory) / "config"
        fixture(config)
        with running(binary, config):
            soap_contract(config)
            scopes = call("device", "GetScopes")
            assert values(scopes, "ScopeItem") and not any("Profile/Streaming" in s for s in values(scopes, "ScopeItem"))
            encoders = {service: describe_encoder(service) for service in ("media", "media2")}
            check_live(config)
        with running(binary, config):
            check_osd_regroup(config)
        check_access(binary, config, encoders)
        check_file(binary, config)
        check_local_live_time(binary, Path(directory) / "osd-local")
        check_ptz_osd(binary, Path(directory) / "osd-ptz")
        check_migration_and_replay(binary, config)
        check_encoder_updates(binary, config)


if __name__ == "__main__":
    main()
