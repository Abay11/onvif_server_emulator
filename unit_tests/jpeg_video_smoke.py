#!/usr/bin/env python3
"""Check JPEG encoder SOAP, live sharing, file inputs, and converted archive replay."""

import argparse
from contextlib import contextmanager
from copy import deepcopy
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from urllib.parse import urlsplit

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


def decode(frame, payload):
    from gi.repository import Gst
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
        return (info.get_value("width"), info.get_value("height")), sample.get_buffer().extract_dup(0, 3)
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
    shutil.copytree(ROOT / "server_configs", config)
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
        "VideoSource": main["VideoSource"], "VideoEncoder": main["VideoEncoder"]})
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
            assert values(info, "TrackToken") == ["Video", "Audio", "Metadata"]
            assert values(info, "RecordingToken") == [recording_token]
            assert [datetime.fromisoformat(value) for value in values(info, "EarliestRecording")] == [start]
            assert [datetime.fromisoformat(value) for value in values(info, "LatestRecording")] == [start + timedelta(seconds=7)]
            def attributes(time, tokens=""):
                return call("search", "GetMediaAttributes", tokens + f"<t:Time>{time}</t:Time>")

            selector = f"<t:RecordingTokens>{recording_token}</t:RecordingTokens>"
            for second, instant in ((0, "2024-01-02T00:00:00Z"), (5, "2024-01-02T03:00:05+03:00")):
                result = attributes(instant, selector)
                assert values(result, "RecordingToken") == [recording_token]
                assert values(result, "TrackToken") == ["Video", "Audio", "Metadata"]
                assert values(result, "Width") == ["800"] and values(result, "Height") == ["600"]
                assert values(result, "Encoding") == ["JPEG", "G711"]
                assert values(result, "Framerate") == ["15"]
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
        check_access(binary, config, encoders)
        check_file(binary, config)
        check_migration_and_replay(binary, config)
        check_encoder_updates(binary, config)


if __name__ == "__main__":
    main()
