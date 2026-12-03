#!/usr/bin/env python3
"""Validate the recording archive across the admin API, Search SOAP, and Replay RTSP."""

import argparse
from contextlib import contextmanager
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
from xml.sax.saxutils import escape

from lxml import etree

from config_validation_smoke import request as admin_request, wait
from https_smoke import SOAP, request, values
from network_smoke import Rtsp, jpeg_payload_type, jpeg_rtp
from rtsp_forward_audio_smoke import configure

ROOT = Path(__file__).resolve().parents[1]
SERVICE = {
    "search": "http://www.onvif.org/ver10/search/wsdl",
    "recording": "http://www.onvif.org/ver10/recording/wsdl",
    "replay": "http://www.onvif.org/ver10/replay/wsdl",
}
TT = "http://www.onvif.org/ver10/schema"
WSNT = "http://docs.oasis-open.org/wsn/b-2"
TOPICS = "http://www.onvif.org/ver10/topics"
ROUTE = "/admin/api/recordings"
KIND = {"kind": "randomized", "recordingMin": 10, "recordingMax": 10, "gapMin": 5, "gapMax": 5}


def utc(seconds):
    return f"2020-01-01T00:00:{seconds:02}Z"


def second(stamp):
    return datetime.fromisoformat(stamp).second


def admin(command=None):
    return admin_request(ROUTE, command, marker="recordings")


def jobs():
    return {entry["channel"]: entry for entry in admin()["jobs"]}


def fill(*channels):
    admin({"action": "fill", "channels": [{"channel": f"Channel{channel}",
           "profile": "ProfileToken0" + (f"_{channel}" if channel else "")} for channel in channels],
           "start": utc(0), "end": utc(42), "template": KIND})


def field(name, value):
    return f"<t:{name}>{escape(str(value))}</t:{name}>"


class Soap:
    def __init__(self, path):
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_schema, load_service_schema
        self.service = {name: load_service_schema(path, f"wsdl/ver10/{name}.wsdl", "26.06") for name in SERVICE}
        self.fault = load_schema(path, resource_faults=True, release="26.06")
        wsdl = etree.parse(str(path / "specs/wsdl/ver10/search.wsdl"))
        namespaces = {"w": "http://schemas.xmlsoap.org/wsdl/", "s": "http://schemas.xmlsoap.org/wsdl/soap12/"}
        for name in ("FindEvents", "GetEventSearchResults"):
            action, = wsdl.xpath(f"//w:binding/w:operation[@name='{name}']/s:operation/@soapAction", namespaces=namespaces)
            assert action == f"{SERVICE['search']}/{name}", (name, action)

    def __call__(self, operation, body="", *, service="search", fault=None, status=200):
        uri = SERVICE[service]
        payload = (f'<s:Envelope xmlns:s="{SOAP}" xmlns:t="{uri}" xmlns:tt="{TT}" xmlns:wsnt="{WSNT}">'
                   f'<s:Body><t:{operation}>{body}</t:{operation}></s:Body></s:Envelope>').encode()
        request_node = etree.fromstring(payload).find(f"{{{SOAP}}}Body")[0]
        self.service[service].validate(etree.tostring(request_node))
        received, _, data = request("http", 8080, f"/onvif/{service}_service", payload,
                                    {"Content-Type": f'application/soap+xml; action="{uri}/{operation}"'})
        assert received == status, (operation, received, data)
        xml = etree.fromstring(data)
        node, = xml.find(f"{{{SOAP}}}Body")
        if fault:
            self.fault.assertValid(xml)
            assert values(node, "Value")[-1] == f"ter:{fault}", etree.tostring(xml)
        else:
            assert node.tag == f"{{{uri}}}{operation}Response", node.tag
            self.service[service].validate(etree.tostring(node))
        return node


def topic(name="Track", dialect="ConcreteSet"):
    return (f'<wsnt:TopicExpression xmlns:archive="{TOPICS}" '
            f'Dialect="http://www.onvif.org/ver10/tev/topicExpression/{dialect}">'
            f'archive:RecordingHistory/{name}/State</wsnt:TopicExpression>')


def content(expression):
    return ('<wsnt:MessageContent Dialect="http://www.onvif.org/ver10/tev/messageContentFilter/ItemFilter">'
            + escape(expression) + '</wsnt:MessageContent>')


def search(soap, start, end=None, *, scope="", filters="", initialize=False, matches=None,
           lifetime="PT10S", fault=None, status=200):
    body = field("StartPoint", start) + (field("EndPoint", end) if end else "")
    body += f"<t:Scope>{scope}</t:Scope><t:SearchFilter>{filters}</t:SearchFilter>"
    body += field("IncludeStartState", str(initialize).lower())
    body += field("MaxMatches", matches) if matches is not None else ""
    result = soap("FindEvents", body + field("KeepAliveTime", lifetime), fault=fault, status=status)
    if not fault:
        return values(result, "SearchToken")[0]


def page(soap, token, maximum=None, state="Completed"):
    args = field("SearchToken", token) + field("MinResults", 100000)
    args += field("MaxResults", maximum) if maximum is not None else ""
    result = soap("GetEventSearchResults", args + field("WaitTime", "P999D"))
    assert values(result, "SearchState") == [state]
    return result.findall(f".//{{{TT}}}Result")


def selectors(*tokens):
    return "".join(f"<tt:IncludedRecordings>{token}</tt:IncludedRecordings>" for token in tokens)


def unpack(node):
    notice = node.find(f"{{{TT}}}Event")
    message = notice.find(f"{{{WSNT}}}Message/{{{TT}}}Message")
    keys = {item.attrib["Name"]: item.attrib["Value"] for item in message.findall(f".//{{{TT}}}SimpleItem")}
    token, = values(node, "RecordingToken")
    track, = values(node, "TrackToken")
    assert token == keys["RecordingToken"] and (track or "") == keys.get("Track", "")
    return (token, track, values(node, "Time")[0], keys.get("IsDataPresent", keys.get("IsRecording")),
            values(node, "StartStateEvent")[0])


def coverage(soap, token, at):
    query = field("RecordingTokens", token) + field("Time", at)
    return soap("GetMediaAttributes", query)


def check_search(soap):
    fill(0, 1)
    initial = jobs()
    assert set(initial) == {"Channel0", "Channel1"}
    first, other = (initial[channel]["recording"] for channel in ("Channel0", "Channel1"))
    assert [(second(span["start"]), second(span["end"])) for span in initial["Channel0"]["coverage"]] == [(0, 10), (15, 25), (30, 40)]
    union = (f'<tt:IncludedSources Type="{TT}/Profile"><tt:Token>ProfileToken0</tt:Token></tt:IncludedSources>'
             + selectors(other) + '<tt:RecordingInformationFilter>boolean(//Track[TrackType = "Video"])'
             ' and contains(//Source/Name, "Channel")</tt:RecordingInformationFilter>')
    video = topic() + content('boolean(//tt:SimpleItem[@Name="Track" and @Value="Video"])')
    token = search(soap, utc(0), utc(42), scope=union, filters=video, matches=5)
    soap("GetRecordingSearchResults", field("SearchToken", token), fault="InvalidToken", status=400)
    assert values(soap("GetSearchState", field("SearchToken", token)), "State") == ["Searching"]
    p1 = page(soap, token, 2, "Searching")
    assert {unpack(node)[0] for node in p1} == {first, other}
    admin({"action": "clear", "channel": "Channel0"})
    p2 = page(soap, token, 2, "Searching")
    p3 = page(soap, token, 2)
    all_events = [unpack(node) for node in p1 + p2 + p3]
    assert [second(event[2]) for event in all_events] == [0, 0, 10, 10, 15]
    assert len(set(all_events)) == 5 and all(event[1] == "Video" for event in all_events)
    for operation in ("GetEventSearchResults", "EndSearch", "GetSearchState"):
        soap(operation, field("SearchToken", token), fault="InvalidToken", status=400)
    assert not page(soap, search(soap, utc(0), utc(42), scope=selectors(first), filters=topic()))
    info = soap("GetRecordingInformation", field("RecordingToken", first))
    assert not values(info, "EarliestRecording") and not values(info, "TrackToken")
    assert values(soap("GetRecordingSummary"), "NumberRecordings") == ["2"]
    assert not values(coverage(soap, first, utc(2)), "TrackToken")
    fill(0)

    gap = search(soap, utc(12), utc(14), scope=selectors(first), filters=topic(), initialize=True)
    gap_events = [unpack(node) for node in page(soap, gap)]
    assert {event[1] for event in gap_events} == {"Audio", "Video"}
    assert all(second(event[2]) == 12 and event[3:] == ("false", "true") for event in gap_events)
    gap = search(soap, utc(12), utc(14), scope=selectors(first), filters=topic())
    assert not page(soap, gap)
    reverse = search(soap, utc(16), utc(9), scope=selectors(first), filters=topic(), initialize=True)
    events = [unpack(node) for node in page(soap, reverse)]
    assert [(second(e[2]), e[3], e[4]) for e in events] == sum(([(stamp, value, virtual)] * 2 for stamp, value, virtual in (
        (16, "true", "true"), (15, "true", "false"), (10, "false", "false"), (9, "true", "true"))), [])
    actual = coverage(soap, first, utc(15))
    assert set(values(actual, "TrackToken")) == {"Video", "Audio"} and "JPEG" in values(actual, "Encoding")
    recordings = soap("GetRecordings", service="recording")
    matching = next(item for item in recordings if values(item, "RecordingToken") == [first])
    assert set(values(matching, "TrackToken")) == set(values(actual, "TrackToken"))
    assert not values(coverage(soap, first, utc(10)), "TrackToken")

    end = search(soap, utc(0), utc(21), scope=selectors(first), filters=video)
    result = soap("EndSearch", field("SearchToken", end))
    assert second(values(result, "Endpoint")[0]) == 21
    soap("GetEventSearchResults", field("SearchToken", end), fault="InvalidToken", status=400)
    old = search(soap, utc(0), filters=video, lifetime="PT0.1S")
    time.sleep(0.25)
    soap("GetEventSearchResults", field("SearchToken", old), fault="InvalidToken", status=400)
    recording = soap("FindRecordings", "<t:Scope/>" + field("KeepAliveTime", "PT10S"))
    recording_token, = values(recording, "SearchToken")
    soap("GetEventSearchResults", field("SearchToken", recording_token), fault="InvalidToken", status=400)
    soap("EndSearch", field("SearchToken", recording_token))
    receiver = "<tt:IncludedSources><tt:Token>ProfileToken0</tt:Token></tt:IncludedSources>"
    assert not page(soap, search(soap, utc(0), utc(42), scope=receiver))
    search(soap, utc(0), filters=topic(dialect="Unsupported"), fault="InvalidFilterFault", status=400)
    sessions = [search(soap, utc(0), matches=0) for _ in range(256)]
    search(soap, utc(0), matches=0, fault="ResourceProblem", status=500)
    for session in sessions:
        assert not page(soap, session)
    print("PASS pinned Search schema, scopes and filters, normalized events, stable paging, and token lifecycle")
    return first, other


def job_mode(soap, job, mode):
    soap("SetRecordingJobMode", field("JobToken", job) + field("Mode", mode), service="recording")


def check_mode_history(soap, first):
    token = jobs()["Channel0"]["job"]
    start = datetime.now(timezone.utc)
    job_mode(soap, token, "Active")
    job_mode(soap, token, "Active")
    time.sleep(0.1)
    job_mode(soap, token, "Idle")
    end = datetime.now(timezone.utc)
    result = search(soap, start.isoformat(), end.isoformat(), scope=selectors(first), filters=topic("Recording"))
    modes = [unpack(node) for node in page(soap, result)]
    assert [(event[0], event[1], event[3], event[4]) for event in modes] == [
        (first, None, "true", "false"), (first, None, "false", "false")]
    inside = datetime.fromisoformat(modes[0][2]) + timedelta(microseconds=1)
    virtual = search(soap, inside.isoformat(), inside.isoformat(), scope=selectors(first),
                     filters=topic("Recording"), initialize=True)
    event, = page(soap, virtual)
    assert unpack(event)[3:] == ("true", "true")
    print("PASS recording mode transitions and virtual state")


def replay_uri(soap, token):
    setup = ("<t:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream>"
             "<tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></t:StreamSetup>")
    return values(soap("GetReplayUri", setup + field("RecordingToken", token), service="replay"), "Uri")[0]


def rtsp_clock(iso):
    return datetime.fromisoformat(iso).strftime("%Y%m%dT%H%M%S.%fZ")


def play(uri, begin, end, selected=None):
    address = urlsplit(uri)
    client = Rtsp(address.hostname, address.port)
    session = None
    try:
        _, sdp = client.request("DESCRIBE", uri, "Accept: application/sdp\r\n")
        payload = jpeg_payload_type(sdp)
        video = sdp.split(b"m=video", 1)[1].split(b"\nm=", 1)[0]
        track = re.search(rb"(?m)^a=control:([^\r\n]+)", video)[1].decode()
        track_uri = track if "://" in track else uri + "/" + track
        response, _ = client.request("SETUP", track_uri,
                                     "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\nRequire: onvif-replay\r\n")
        session = re.search(r"(?im)^Session:\s*([^;\r\n]+)", response)[1]
        time_range = f"clock={rtsp_clock(begin)}-{rtsp_clock(end)}"
        client.request("PLAY", uri, f"Session: {session}\r\nRequire: onvif-replay\r\nRange: {time_range}\r\n",
                       expected=200 if selected else 457)
        if not selected:
            client.socket.settimeout(0.4)
            try:
                while True:
                    channel, _ = client.interleaved()
                    assert channel != 0, "Unexpected replay video RTP after 457"
            except (socket.timeout, EOFError):
                return
        client.socket.settimeout(5)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            channel, packet = client.interleaved()
            if channel != 0:
                continue
            fragment, extension = jpeg_rtp(packet, payload, (1280, 720))
            if fragment != 0:
                continue
            assert extension[:2] == b"\xab\xac", extension
            seconds = int.from_bytes(extension[4:8], "big") - 2208988800
            seconds += int.from_bytes(extension[8:12], "big") / 2**32
            expected = datetime.fromisoformat(selected).timestamp()
            assert expected - 0.02 <= seconds < expected + 1, (seconds, expected, extension)
            assert extension[13] == client.sequence & 255
            return
        raise AssertionError("Replay produced no JPEG frame")
    finally:
        try:
            if session:
                client.socket.settimeout(3)
                client.request("TEARDOWN", uri, f"Session: {session}\r\n")
        except (OSError, EOFError):
            pass
        finally:
            client.socket.close()


def check_replay(soap, first, other):
    uri = replay_uri(soap, first)
    play(uri, utc(2), utc(8), utc(2))
    play(uri, utc(12), utc(20), utc(15))
    play(uri, utc(12), utc(15))
    play(uri, utc(45), utc(50))
    cleared = replay_uri(soap, other)
    admin({"action": "clear", "channel": "Channel1"})
    play(cleared, utc(2), utc(8))
    assert not jobs()["Channel1"]["coverage"]
    print("PASS RTSP inside footage, gap start RTP timestamp, and silent 457 for out-of-range and cleared footage")


@contextmanager
def running(binary, config, log):
    with log.open("w+") as output:
        process = subprocess.Popen([str(binary.resolve()), str(config)], stdout=output, stderr=subprocess.STDOUT)
        try:
            wait(process)
            yield
        except BaseException:
            output.seek(0)
            print(output.read())
            raise
        finally:
            process.terminate()
            process.wait(timeout=10)


def main(args):
    soap = Soap(args.contract)
    with tempfile.TemporaryDirectory(prefix="onvif-recording-storage-") as temporary:
        directory = Path(temporary)
        config = directory / "configs"
        configure(config, False)
        (config / "discovery.config").write_text(json.dumps({"enabled": False}))
        with running(args.binary, config, directory / "search.log"):
            first, other = check_search(soap)
            check_mode_history(soap, first)
            if args.search_only:
                return
            check_replay(soap, first, other)
            fill(1)
            before = jobs()
            job_mode(soap, before["Channel0"]["job"], "Active")
            time.sleep(0.1)
        restart = datetime.now(timezone.utc)
        with running(args.binary, config, directory / "restart.log"):
            restored = jobs()
            assert restored["Channel0"]["mode"] == "Active"
            assert restored["Channel0"]["recording"] == first
            assert restored["Channel0"]["job"] == before["Channel0"]["job"]
            assert restored["Channel0"]["coverage"][:3] == before["Channel0"]["coverage"][:3]
            assert restored["Channel1"] == before["Channel1"]
            latest = restored["Channel0"]["coverage"][-1]
            assert datetime.fromisoformat(latest["start"]) >= restart
            assert values(coverage(soap, first, latest["start"]), "TrackToken")
            history = page(soap, search(soap, utc(0), utc(42), scope=selectors(first), filters=topic()))
            assert sorted({second(unpack(event)[2]) for event in history}) == [0, 10, 15, 25, 30, 40]
            uri = replay_uri(soap, first)
            play(uri, utc(12), utc(20), utc(15))
            admin({"action": "clear", "channel": "Channel0"})
            assert jobs()["Channel1"] == restored["Channel1"]
            assert not values(coverage(soap, first, utc(2)), "TrackToken")
            play(uri, utc(2), utc(8))
            fresh = replay_uri(soap, other)
            play(fresh, utc(2), utc(8), utc(2))
        with running(args.binary, config, directory / "clear-restart.log"):
            assert jobs()["Channel0"]["recording"] == first
            assert jobs()["Channel1"] == restored["Channel1"]
            assert not page(soap, search(soap, utc(0), utc(42), scope=selectors(first), filters=topic()))
            play(replay_uri(soap, first), utc(2), utc(8))
        print("PASS archive fill, Active restart, Search and Replay agreement, and persistent isolated clear")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    parser.add_argument("--contract", type=Path, required=True)
    parser.add_argument("--search-only", action="store_true")
    main(parser.parse_args())
