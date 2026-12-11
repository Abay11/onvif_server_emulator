#!/usr/bin/env python3
"""Validate the recording archive across the admin API, Search SOAP, and Replay RTSP."""

import argparse
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
import json
import math
import os
from pathlib import Path
import re
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
from xml.sax.saxutils import escape
from zoneinfo import ZoneInfo

from lxml import etree

from config_validation_smoke import request as admin_request, wait
from https_smoke import SOAP, request, values
from jpeg_video_smoke import crop, decode, jpeg_frames, read_timestamp
from network_smoke import Rtsp, jpeg_payload_type, jpeg_rtp, udp_pair
from rtsp_forward_audio_smoke import configure
from rtsp_metadata_smoke import Receiver

ROOT = Path(__file__).resolve().parents[1]
REPLAY_ZONE = ZoneInfo("America/New_York")
SERVICE = {
    "device": "http://www.onvif.org/ver10/device/wsdl",
    "event": "http://www.onvif.org/ver10/events/wsdl",
    "media": "http://www.onvif.org/ver10/media/wsdl",
    "media2": "http://www.onvif.org/ver20/media/wsdl",
    "search": "http://www.onvif.org/ver10/search/wsdl",
    "recording": "http://www.onvif.org/ver10/recording/wsdl",
    "receiver": "http://www.onvif.org/ver10/receiver/wsdl",
    "replay": "http://www.onvif.org/ver10/replay/wsdl",
}
WSDL = {
    "device": "ver10/device/wsdl/devicemgmt",
    "event": "ver10/events/wsdl/event",
    "media": "ver10/media/wsdl/media",
    "media2": "ver20/media/wsdl/media",
}
TT = "http://www.onvif.org/ver10/schema"
WSNT = "http://docs.oasis-open.org/wsn/b-2"
WSTOP = "http://docs.oasis-open.org/wsn/t-1"
XSD = "http://www.w3.org/2001/XMLSchema"
TOPICS = "http://www.onvif.org/ver10/topics"
ROUTE = "/admin/api/recordings"
KIND = {"kind": "randomized", "recordingMin": 10, "recordingMax": 10, "gapMin": 5, "gapMax": 5}
VIDEO_FILTER = 'boolean(//Track[TrackType = "Video"])'
AUDIO_FILTER = 'boolean(//Track[TrackType = "Audio"])'
METADATA_FILTER = 'boolean(//Track[TrackType = "Metadata"])'
RECORDING_TRACKS = {
    "Channel0": {"Video", "Audio", "Metadata"},
    "Channel1": {"Video", "Metadata"},
    "Channel2": {"Video"},
}


def utc(seconds):
    return f"2020-01-01T00:00:{seconds:02}Z"


def second(stamp):
    return datetime.fromisoformat(stamp).second


def admin(command=None):
    return admin_request(ROUTE, command, marker="recordings")


def jobs():
    return {entry["channel"]: entry for entry in admin()["jobs"]}


def saved_channels(path):
    document = json.loads(path.read_text())
    assert int(document["version"]) == 1
    jobs_by_token = {job["token"]: job for job in document["jobs"]}
    channels = {}
    for recording in document["recordings"]:
        source = recording["sources"][int(recording["source"])]
        if source["channel"]:
            video = next(track for track in recording["tracks"] if track["type"] == "Video")
            channels[source["channel"]] = {"source": source, "intervals": video["history"],
                                           "modeHistory": jobs_by_token[recording["channelJob"]]["modeHistory"]}
    return channels


def fill(*channels, start=0, end=25, template=KIND):
    admin({"action": "fill", "channels": [{"channel": f"Channel{channel}",
           "profile": "ProfileToken0" + (f"_{channel}" if channel else "")} for channel in channels],
           "start": utc(start), "end": utc(end), "template": template})


def field(name, value):
    return f"<t:{name}>{escape(str(value))}</t:{name}>"


class Soap:
    def __init__(self, path):
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_schema, load_service_schema
        self.service = {name: load_service_schema(path, f"wsdl/{WSDL.get(name, 'ver10/' + name)}.wsdl", "26.06")
                        for name in SERVICE}
        self.fault = load_schema(path, resource_faults=True, release="26.06")
        namespaces = {"w": "http://schemas.xmlsoap.org/wsdl/", "s": "http://schemas.xmlsoap.org/wsdl/soap12/"}
        for service, operations in (
                ("search", ("FindEvents", "GetEventSearchResults")),
                ("replay", ("GetServiceCapabilities",)),
                ("recording", ("GetRecordingOptions", "GetServiceCapabilities", "CreateRecording",
                               "DeleteRecording", "GetRecordings", "GetRecordingConfiguration", "SetRecordingConfiguration",
                               "CreateTrack", "GetTrackConfiguration", "SetTrackConfiguration", "DeleteTrack",
                               "CreateRecordingJob", "SetRecordingJobConfiguration", "GetRecordingJobs",
                               "GetRecordingJobConfiguration", "GetRecordingJobState", "SetRecordingJobMode",
                               "DeleteRecordingJob")),
                ("receiver", ("GetServiceCapabilities", "GetReceivers", "GetReceiver", "CreateReceiver",
                              "ConfigureReceiver", "SetReceiverMode", "GetReceiverState", "DeleteReceiver"))):
            wsdl = etree.parse(str(path / f"specs/wsdl/ver10/{service}.wsdl"))
            for name in operations:
                action, = wsdl.xpath("//w:binding/w:operation[@name=$name]/s:operation/@soapAction",
                                     namespaces=namespaces, name=name)
                assert action == f"{SERVICE[service]}/{name}", (name, action)

    def __call__(self, operation, body="", *, service="search", fault=None, status=200, scheme="http"):
        uri = SERVICE[service]
        payload = (f'<s:Envelope xmlns:s="{SOAP}" xmlns:t="{uri}" xmlns:tt="{TT}" xmlns:wsnt="{WSNT}">'
                   f'<s:Body><t:{operation}>{body}</t:{operation}></s:Body></s:Envelope>').encode()
        request_node = etree.fromstring(payload).find(f"{{{SOAP}}}Body")[0]
        self.service[service].validate(etree.tostring(request_node))
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT) if scheme == "https" else None
        if context:
            context.check_hostname = False
            context.verify_mode = ssl.CERT_NONE  # The disposable server generates its own certificate.
        received, _, data = request(scheme, 8443 if context else 8080, f"/onvif/{service}_service", payload,
                                    {"Content-Type": f'application/soap+xml; action="{uri}/{operation}"'}, context)
        assert received == status, (operation, received, data)
        xml = etree.fromstring(data)
        node, = xml.find(f"{{{SOAP}}}Body")
        if fault:
            self.fault.assertValid(xml)
            receiver_faults = {"ResourceProblem", "MaxRecordings", "MaxTracks", "MaxRecordingJobs",
                               "MaxReceivers", "CannotDeleteReceiver", "UnsupportedStorageStrategy"}
            code = ["s:Receiver", "ter:Action"] if fault in receiver_faults else ["s:Sender", "ter:InvalidArgVal"]
            assert values(node, "Value") == [*code, f"ter:{fault}"], etree.tostring(xml)
        else:
            assert node.tag == f"{{{uri}}}{operation}Response", node.tag
            self.service[service].validate(etree.tostring(node))
        return node


def check_capabilities(soap):
    device = SERVICE["device"]
    expected = {
        "search": {"MetadataSearch": "false", "GeneralStartEvents": "false"},
        "replay": {"ReversePlayback": "false", "RTP_RTSP_TCP": "true", "SessionTimeoutRange": "10 3600"},
    }
    by_transport = {}
    for scheme, port in (("http", 8080), ("https", 8443)):
        direct = {}
        for service in (*expected, "recording", "receiver"):
            caps, = soap("GetServiceCapabilities", service=service, scheme=scheme)
            assert caps.tag == f"{{{SERVICE[service]}}}Capabilities"
            if service in expected:
                assert caps.attrib == expected[service]
            direct[service] = caps

        recording = direct["recording"].attrib
        assert recording["Options"] == recording["MetadataRecording"] == "true"
        assert recording["DynamicRecordings"] == recording["DynamicTracks"] == "true"
        assert sorted(recording["Encoding"].split()) == ["AAC", "G711", "G726", "JPEG"]
        assert float(recording["MaxRecordings"]) == 19 and int(recording["MaxRecordingJobs"]) == 38
        rate, total = float(recording["MaxRate"]), float(recording["MaxTotalRate"])
        assert math.isfinite(rate) and math.isfinite(total) and 0 < rate <= total
        assert total == rate * 19

        for literal in ("true", "1", "false", "0", " true\n"):
            listing = soap("GetServices", field("IncludeCapability", literal), service="device", scheme=scheme)
            for service, caps in direct.items():
                entry, = [item for item in listing if values(item, "Namespace") == [SERVICE[service]]]
                assert values(entry, "XAddr") == [f"{scheme}://127.0.0.1:{port}/onvif/{service}_service"]
                assert entry.find(f"{{{device}}}Version") is not None
                wrapper = entry.find(f"{{{device}}}Capabilities")
                if literal.strip() in ("true", "1"):
                    nested, = wrapper
                    assert nested.tag == caps.tag and nested.attrib == caps.attrib
                    soap.service[service].validate(etree.tostring(nested))
                else:
                    assert wrapper is None
        by_transport[scheme] = {service: dict(caps.attrib) for service, caps in direct.items()}
    assert by_transport["http"] == by_transport["https"]
    print("PASS Device, Recording Control, Search and Replay capabilities over HTTP and HTTPS with all four boolean literals")


def check_disabled_services(binary, soap, config, directory):
    disabled = directory / "services-disabled"
    shutil.copytree(config, disabled)
    device = disabled / "device.config"
    settings = json.loads(device.read_text())
    hidden = {SERVICE["recording"], SERVICE["replay"], SERVICE["receiver"]}
    for entry in settings["GetServices"]:
        if entry["namespace"] in hidden:
            entry["Enabled"] = False
    device.write_text(json.dumps(settings))
    with running(binary, disabled, directory / "services-disabled.log"):
        for scheme in ("http", "https"):
            for literal in ("true", "1", "false", "0"):
                listing = soap("GetServices", field("IncludeCapability", literal), service="device", scheme=scheme)
                assert hidden.isdisjoint(values(listing, "Namespace"))
    print("PASS Device omits disabled Recording Control and Replay advertisements")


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


def source(profile):
    return f'<tt:IncludedSources Type="{TT}/Profile"><tt:Token>{profile}</tt:Token></tt:IncludedSources>'


def recording_filter(expression):
    return f"<tt:RecordingInformationFilter>{escape(expression)}</tt:RecordingInformationFilter>"


def find_recordings(soap, scope="", *, matches=None, lifetime="PT10S", fault=None):
    body = f"<t:Scope>{scope}</t:Scope>"
    if matches is not None:
        body += field("MaxMatches", matches)
    result = soap("FindRecordings", body + field("KeepAliveTime", lifetime), fault=fault, status=400 if fault else 200)
    if not fault:
        return values(result, "SearchToken")[0]


def recording_page(soap, token, *, maximum=None, minimum=None, wait_time=None, scheme="http"):
    args = field("SearchToken", token)
    for name, value in (("MinResults", minimum), ("MaxResults", maximum), ("WaitTime", wait_time)):
        if value is not None:
            args += field(name, value)
    result = soap("GetRecordingSearchResults", args, scheme=scheme)
    state, = values(result, "SearchState")
    return state, result.findall(f".//{{{TT}}}RecordingInformation")


def information_signature(node):
    return [(child.tag, child.text, dict(child.attrib)) for child in list(node.iter())[1:]]


def track_identities(node):
    return {tuple(values(track, "TrackToken") + values(track, "TrackType"))
            for track in node.findall(f".//{{{TT}}}Track")}


def check_empty_archive(soap):
    assert not list(soap("GetRecordings", service="recording"))
    assert not jobs()
    summary = soap("GetRecordingSummary")
    assert values(summary, "NumberRecordings") == ["0"]
    for name in ("DataFrom", "DataUntil"):
        assert datetime.fromisoformat(values(summary, name)[0]) == datetime.fromtimestamp(0, timezone.utc)
    assert recording_page(soap, find_recordings(soap)) == ("Completed", [])


def check_recording_search(soap, archive):
    first, second_token, third = [archive[f"Channel{channel}"]["recording"] for channel in range(3)]
    all_tokens = {first, second_token, third}
    info = {token: soap("GetRecordingInformation", field("RecordingToken", token))[0] for token in all_tokens}
    video, audio, metadata = VIDEO_FILTER, AUDIO_FILTER, METADATA_FILTER
    for expression, expected in (("", all_tokens), (video, all_tokens), (audio, {first}),
                                 (metadata, {first, second_token}), (f"{video} and {audio}", {first}),
                                 (f"{video} and {metadata}", {first, second_token}),
                                 (f"{video} and not({video})", set())):
        scope = recording_filter(expression) if expression else ""
        state, found = recording_page(soap, find_recordings(soap, scope))
        assert state == "Completed" and len(found) == len(expected), (expression, state, found)
        assert {values(item, "RecordingToken")[0] for item in found} == expected
        for item in found:
            token = values(item, "RecordingToken")[0]
            assert information_signature(item) == information_signature(info[token])

    union = source("ProfileToken0") + selectors(first, second_token, third) + recording_filter(metadata)
    state, found = recording_page(soap, find_recordings(soap, union))
    assert state == "Completed" and {values(item, "RecordingToken")[0] for item in found} == {first, second_token}
    assert len(found) == 2
    state, found = recording_page(soap, find_recordings(soap, source("ProfileToken0") + selectors(second_token)))
    assert state == "Completed" and len(found) == 2
    assert {values(item, "RecordingToken")[0] for item in found} == {first, second_token}
    assert recording_page(soap, find_recordings(soap, source("ProfileToken1"))) == ("Completed", [])
    for token in ("", "unknown-recording"):
        soap("GetRecordingInformation", field("RecordingToken", token), fault="InvalidToken", status=400)
    find_recordings(soap, selectors("unknown-recording"), fault="InvalidToken")
    find_recordings(soap, source("unknown-profile"), fault="InvalidSource")
    print("PASS report track filters, selector union and faults, and agreement with Recording Control and Search")


def check_recording_sessions(soap, archive):
    tokens = {job["recording"] for job in archive.values()}
    limited = find_recordings(soap, matches=2)
    with ThreadPoolExecutor(max_workers=2) as pool:
        pages = [pool.submit(recording_page, soap, limited, maximum=1, minimum=2147483647,
                             wait_time="P999D", scheme=scheme) for scheme in ("http", "https")]
        replies = [page.result() for page in pages]
    assert {state for state, _ in replies} == {"Searching", "Completed"}
    assert all(len(items) == 1 for _, items in replies)
    found = {values(items[0], "RecordingToken")[0] for _, items in replies}
    assert len(found) == 2 and found <= tokens
    soap("GetRecordingSearchResults", field("SearchToken", limited), fault="InvalidToken", status=400)

    before = time.monotonic()
    state, found = recording_page(soap, find_recordings(soap), minimum=2147483647, wait_time="P999D")
    assert state == "Completed" and len(found) == len(tokens)
    assert time.monotonic() - before < 3
    state, found = recording_page(soap, find_recordings(soap), minimum=-1, wait_time="-PT1S")
    assert state == "Completed" and len(found) == len(tokens)

    started = time.monotonic()
    renewed = find_recordings(soap, lifetime="PT10S")
    soap("GetEventSearchResults", field("SearchToken", renewed), fault="InvalidToken", status=400)
    time.sleep(5.5)
    assert values(soap("GetSearchState", field("SearchToken", renewed)), "State") == ["Searching"]
    state, first_page = recording_page(soap, renewed, maximum=1)
    assert state == "Searching"
    time.sleep(5.5)
    assert time.monotonic() - started > 10
    state, last_page = recording_page(soap, renewed)
    assert state == "Completed"
    assert {values(item, "RecordingToken")[0] for item in first_page + last_page} == tokens
    assert len(first_page + last_page) == len(tokens)
    for operation in ("GetRecordingSearchResults", "GetSearchState", "EndSearch"):
        soap(operation, field("SearchToken", renewed), fault="InvalidToken", status=400)
    soap("GetRecordingSearchResults", field("SearchToken", "unknown-search"), fault="InvalidToken", status=400)

    ended = find_recordings(soap)
    soap("EndSearch", field("SearchToken", ended))
    soap("GetRecordingSearchResults", field("SearchToken", ended), fault="InvalidToken", status=400)
    expiring = find_recordings(soap, lifetime="PT0.8S")
    time.sleep(0.5)
    assert recording_page(soap, expiring, maximum=1)[0] == "Searching"
    time.sleep(1)
    soap("GetRecordingSearchResults", field("SearchToken", expiring), fault="InvalidToken", status=400)
    print("PASS concurrent distinct recording pages, eager results, 10-second keep-alive, expiry and terminal faults")


def unpack(node):
    notice = node.find(f"{{{TT}}}Event")
    message = notice.find(f"{{{WSNT}}}Message/{{{TT}}}Message")
    keys = {item.attrib["Name"]: item.attrib["Value"] for item in message.findall(f".//{{{TT}}}SimpleItem")}
    token, = values(node, "RecordingToken")
    track, = values(node, "TrackToken")
    assert token == keys["RecordingToken"] and (track or "") == keys.get("Track", "")
    return (token, track, values(node, "Time")[0], keys.get("IsDataPresent", keys.get("IsRecording")),
            values(node, "StartStateEvent")[0])


def qualified(node, name):
    prefix, local = name.split(":", 1)
    return node.nsmap[prefix], local


def archive_topics(soap):
    topics = soap("GetEventProperties", service="event").find(f"{{{WSTOP}}}TopicSet/{{{TOPICS}}}RecordingHistory")
    descriptions = {}
    for kind in ("Track", "Recording"):
        state = topics.find(f"{kind}/State")
        assert state.get(f"{{{WSTOP}}}topic") in ("true", "1")
        message = state.find(f"{{{TT}}}MessageDescription")
        assert message.get("IsProperty") in ("true", "1")
        source_fields = {item.attrib["Name"]: qualified(item, item.attrib["Type"])
                         for item in message.findall(f"{{{TT}}}Source/{{{TT}}}SimpleItemDescription")}
        data_fields = {item.attrib["Name"]: qualified(item, item.attrib["Type"])
                       for item in message.findall(f"{{{TT}}}Data/{{{TT}}}SimpleItemDescription")}
        expected = {"RecordingToken": (TT, "ReferenceToken")}
        if kind == "Track":
            expected["Track"] = TT, "ReferenceToken"
        assert source_fields == expected
        assert data_fields == {("IsDataPresent" if kind == "Track" else "IsRecording"): (XSD, "boolean")}
        descriptions[f"RecordingHistory/{kind}/State"] = (source_fields.keys(), data_fields.keys())
    return descriptions


def check_notification(node, descriptions, token, tracks):
    notice = node.find(f"{{{TT}}}Event")
    topic_node = notice.find(f"{{{WSNT}}}Topic")
    namespace, path = qualified(topic_node, topic_node.text)
    assert namespace == TOPICS
    expected_source, expected_data = descriptions[path]
    message = notice.find(f"{{{WSNT}}}Message/{{{TT}}}Message")
    source = {item.attrib["Name"]: item.attrib["Value"] for item in message.findall(f"{{{TT}}}Source/{{{TT}}}SimpleItem")}
    data = {item.attrib["Name"]: item.attrib["Value"] for item in message.findall(f"{{{TT}}}Data/{{{TT}}}SimpleItem")}
    assert source.keys() == expected_source and data.keys() == expected_data
    assert source["RecordingToken"] == token
    _, track, timestamp, _, virtual = unpack(node)
    assert message.attrib["UtcTime"] == timestamp
    assert message.attrib["PropertyOperation"] == ("Initialized" if virtual == "true" else "Changed")
    if "Track" in source:
        assert track in tracks


def check_event_bounds(soap, descriptions):
    recordings = soap("GetRecordings", service="recording")
    recording, = [item for item in recordings
                  if values(item, "SourceId") == ["urn:onvif-emulator:channel:Channel2"]]
    token, = values(recording, "RecordingToken")
    info = soap("GetRecordingInformation", field("RecordingToken", token))
    assert values(info, "RecordingToken") == [token]
    assert values(info, "RecordingStatus") == ["Stopped"]
    begin = datetime.fromisoformat(values(info, "EarliestRecording")[0])
    finish = datetime.fromisoformat(values(info, "LatestRecording")[0])
    interval = coverage(soap, token, (begin + (finish - begin) / 2).isoformat())
    assert datetime.fromisoformat(values(interval, "From")[0]) == begin
    assert datetime.fromisoformat(values(interval, "Until")[0]) == finish
    tracks = set(values(info, "TrackToken"))
    assert tracks == set(values(recording, "TrackToken")) == {"Video"}
    tick = timedelta(seconds=1)
    starts = [(begin, "true")]
    ends = [(finish, "false")]
    for start, end, expected in (
        (begin - tick, finish + tick, starts + ends),
        (begin, finish, starts + ends),
        (begin + tick, finish - tick, []),
        (finish + tick, begin - tick, ends + starts),
        (finish, begin, ends + starts),
        (finish - tick, begin + tick, []),
    ):
        for initialize in (False, True):
            events = page(soap, search(soap, start.isoformat(), end.isoformat(), scope=selectors(token),
                                       filters=topic(), initialize=initialize))
            for node in events:
                check_notification(node, descriptions, token, tracks)
            actual = [(datetime.fromisoformat(stamp), value, virtual)
                      for _, _, stamp, value, virtual in map(unpack, events)]
            expected_states = [(stamp, value, "false") for stamp, value in expected]
            if initialize:
                boundary = lambda stamp: (stamp, str(begin <= stamp < finish).lower(), "true")
                expected_states.insert(0, boundary(start))
                if end < start:
                    position = next((i for i, event in enumerate(expected_states) if event[0] == end),
                                    len(expected_states))
                    expected_states.insert(position, boundary(end))
            assert actual == expected_states, (start, end, initialize, actual, expected_states)
    for start, end, match in ((begin, finish, starts[0]), (finish, begin, ends[0])):
        node, = page(soap, search(soap, start.isoformat(), end.isoformat(), scope=selectors(token),
                                  filters=topic(), matches=1))
        check_notification(node, descriptions, token, tracks)
        _, _, stamp, value, _ = unpack(node)
        assert (datetime.fromisoformat(stamp), value) == match
    print("PASS forward and reverse archive boundaries, virtual state, and first matching event")


def check_event_renewal(soap, archive):
    recording = archive["Channel0"]["recording"]
    started = time.monotonic()
    token = search(soap, utc(0), utc(25), scope=selectors(recording), filters=topic(), lifetime="PT3S")
    created = time.monotonic()
    time.sleep(1.5)
    first, = page(soap, token, maximum=1, state="Searching")
    first_fetched = time.monotonic()
    assert first_fetched < started + 3
    time.sleep(max(0, created + 3.25 - time.monotonic()))
    assert time.monotonic() < first_fetched + 3
    after_deadline, = page(soap, token, maximum=1, state="Searching")
    assert unpack(first) != unpack(after_deadline)
    time.sleep(3.25)
    soap("GetEventSearchResults", field("SearchToken", token), fault="InvalidToken", status=400)
    print("PASS partial event pages renew the session past its original deadline, then expire with matches pending")


def coverage(soap, token, at):
    query = field("RecordingTokens", token) + field("Time", at)
    return soap("GetMediaAttributes", query)


def prepare_archive(soap):
    fill(0, 1)
    fill(2, start=1, end=42, template={"kind": "continuous"})
    initial = jobs()
    assert set(initial) == {"Channel0", "Channel1", "Channel2"}
    expected = {"Channel0": [(0, 10), (15, 25)], "Channel1": [(0, 10), (15, 25)], "Channel2": [(1, 42)]}
    recordings = {values(node, "RecordingToken")[0]: node for node in soap("GetRecordings", service="recording")}
    assert set(recordings) == {entry["recording"] for entry in initial.values()}
    for channel, spans in expected.items():
        tracks = RECORDING_TRACKS[channel]
        entry = initial[channel]
        token = entry["recording"]
        assert token and entry["mode"] == "Idle"
        assert [(second(span["start"]), second(span["end"])) for span in entry["coverage"]] == spans
        info = soap("GetRecordingInformation", field("RecordingToken", token))
        assert values(info, "RecordingToken") == [token]
        assert values(info, "RecordingStatus") == ["Stopped"]
        assert track_identities(recordings[token]) == track_identities(info) == {(track, track) for track in tracks}
        assert datetime.fromisoformat(values(info, "EarliestRecording")[0]) == datetime.fromisoformat(utc(spans[0][0]))
        assert datetime.fromisoformat(values(info, "LatestRecording")[0]) == datetime.fromisoformat(utc(spans[-1][1]))
    summary = soap("GetRecordingSummary")
    assert values(summary, "NumberRecordings") == ["3"]
    assert datetime.fromisoformat(values(summary, "DataFrom")[0]) == datetime.fromisoformat(utc(0))
    assert datetime.fromisoformat(values(summary, "DataUntil")[0]) == datetime.fromisoformat(utc(42))
    print("PASS three stopped recordings with known UTC bounds and Video, Audio, and Metadata tracks")
    return initial


def recording_options(soap, token, profile):
    namespace = SERVICE["recording"]
    options, = soap("GetRecordingOptions", field("RecordingToken", token), service="recording")
    assert options.tag == f"{{{namespace}}}Options"
    job, track = options
    assert job.tag == f"{{{namespace}}}Job"
    assert job.attrib["Spare"] == "1"
    assert profile in job.attrib["CompatibleSources"].split()
    assert track.tag == f"{{{namespace}}}Track"
    assert track.attrib == dict.fromkeys(("SpareTotal", "SpareVideo", "SpareAudio", "SpareMetadata"), "0")



def check_search(soap, initial):
    first, other = (initial[channel]["recording"] for channel in ("Channel0", "Channel1"))
    union = (f'<tt:IncludedSources Type="{TT}/Profile"><tt:Token>ProfileToken0</tt:Token></tt:IncludedSources>'
             + selectors(other) + '<tt:RecordingInformationFilter>boolean(//Track[TrackType = "Video"])'
             ' and contains(//Source/Name, "Channel")</tt:RecordingInformationFilter>')
    video = topic() + content('boolean(//tt:SimpleItem[@Name="Track" and @Value="Video"])')
    token = search(soap, utc(0), utc(42), scope=union, filters=video, matches=5)
    soap("GetRecordingSearchResults", field("SearchToken", token), fault="InvalidToken", status=400)
    assert values(soap("GetSearchState", field("SearchToken", token)), "State") == ["Searching"]
    p1 = page(soap, token, 2, "Searching")
    assert {unpack(node)[0] for node in p1} == {first, other}
    recording_snapshot = find_recordings(soap, selectors(first))
    recordings = soap("GetRecordings", service="recording")
    token_from_listing, = [token for token in values(recordings, "RecordingToken") if token == first]
    recording_options(soap, token_from_listing, "ProfileToken0")
    soap("GetRecordingOptions", field("RecordingToken", initial["Channel0"]["job"]), service="recording",
         fault="NoRecording", status=400)
    admin({"action": "clear", "channel": "Channel0"})
    recording_options(soap, token_from_listing, "ProfileToken0")
    print("PASS Recording Control options and NoRecording fault against the pinned contract")
    snapshot_state, snapshot = recording_page(soap, recording_snapshot)
    assert snapshot_state == "Completed" and values(snapshot[0], "EarliestRecording")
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
    state, cleared = recording_page(soap, find_recordings(soap, selectors(first)))
    assert state == "Completed" and len(cleared) == 1
    assert information_signature(cleared[0]) == information_signature(info[0])
    assert values(soap("GetRecordingSummary"), "NumberRecordings") == ["3"]
    assert not values(coverage(soap, first, utc(2)), "TrackToken")
    fill(0)

    gap = search(soap, utc(12), utc(14), scope=selectors(first), filters=topic(), initialize=True)
    gap_events = [unpack(node) for node in page(soap, gap)]
    assert {event[1] for event in gap_events} == {"Audio", "Video", "Metadata"}
    assert all(second(event[2]) == 12 and event[3:] == ("false", "true") for event in gap_events)
    gap = search(soap, utc(12), utc(14), scope=selectors(first), filters=topic())
    assert not page(soap, gap)
    reverse = search(soap, utc(16), utc(9), scope=selectors(first), filters=topic(), initialize=True)
    events = [unpack(node) for node in page(soap, reverse)]
    assert [(second(e[2]), e[3], e[4]) for e in events] == sum(([(stamp, value, virtual)] * 3 for stamp, value, virtual in (
        (16, "true", "true"), (15, "true", "false"), (10, "false", "false"), (9, "true", "true"))), [])
    actual = coverage(soap, first, utc(15))
    assert set(values(actual, "TrackToken")) == {"Video", "Audio", "Metadata"} and "JPEG" in values(actual, "Encoding")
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


def check_mode_history(soap, first, descriptions):
    token = jobs()["Channel0"]["job"]
    start = datetime.now(timezone.utc)
    job_mode(soap, token, "Active")
    job_mode(soap, token, "Active")
    time.sleep(0.1)
    job_mode(soap, token, "Idle")
    end = datetime.now(timezone.utc)
    result = search(soap, start.isoformat(), end.isoformat(), scope=selectors(first), filters=topic("Recording"))
    notifications = page(soap, result)
    for node in notifications:
        check_notification(node, descriptions, first, set())
    modes = [unpack(node) for node in notifications]
    assert [(event[0], event[1], event[3], event[4]) for event in modes] == [
        (first, None, "true", "false"), (first, None, "false", "false")]
    inside = datetime.fromisoformat(modes[0][2]) + timedelta(microseconds=1)
    virtual = search(soap, inside.isoformat(), inside.isoformat(), scope=selectors(first),
                     filters=topic("Recording"), initialize=True)
    event, = page(soap, virtual)
    check_notification(event, descriptions, first, set())
    assert unpack(event)[3:] == ("true", "true")
    print("PASS recording mode transitions and virtual state")


def replay_uri(soap, token, protocol="RTSP"):
    setup = ("<t:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream>"
             f"<tt:Transport><tt:Protocol>{protocol}</tt:Protocol></tt:Transport></t:StreamSetup>")
    return values(soap("GetReplayUri", setup + field("RecordingToken", token), service="replay"), "Uri")[0]


def rtsp_clock(iso):
    return datetime.fromisoformat(iso).strftime("%Y%m%dT%H%M%S.%fZ")


def play(uri, begin, end, selected=None, *, through=None, metadata=False):
    address = urlsplit(uri)
    client = Rtsp(address.hostname, address.port)
    session = None
    try:
        _, sdp = client.request("DESCRIBE", uri, "Accept: application/sdp\r\n")
        payload = jpeg_payload_type(sdp)
        media_sections = re.split(rb"(?m)^m=", sdp)[1:]
        video, = [index * 2 for index, media in enumerate(media_sections) if media.startswith(b"video ")]
        if metadata:
            metadata_channel, = [index * 2 for index, media in enumerate(media_sections)
                                 if media.startswith(b"application ")]
            metadata_payload = int(re.search(rb"(?im)^a=rtpmap:(\d+) VND\.ONVIF\.METADATA/90000\r?$",
                                             media_sections[metadata_channel // 2])[1])
        metadata_sides = set()
        video_ready = False
        for index, media in enumerate(media_sections):
            track = re.search(rb"(?m)^a=control:([^\r\n]+)", media)[1].decode()
            track_uri = track if "://" in track else uri + "/" + track
            channel = index * 2
            headers = (f"Transport: RTP/AVP/TCP;unicast;interleaved={channel}-{channel + 1}\r\n"
                       "Require: onvif-replay\r\n")
            if session:
                headers += f"Session: {session}\r\n"
            response, _ = client.request("SETUP", track_uri, headers)
            session = re.search(r"(?im)^Session:\s*([^;\r\n]+)", response)[1]
        time_range = f"clock={rtsp_clock(begin)}-{rtsp_clock(end)}"
        client.request("PLAY", uri, f"Session: {session}\r\nRequire: onvif-replay\r\nRange: {time_range}\r\n",
                       expected=200 if selected else 457)
        if not selected:
            client.socket.settimeout(0.4)
            try:
                while True:
                    channel, _ = client.interleaved()
                    assert channel % 2, "Unexpected replay RTP after 457"
            except (socket.timeout, EOFError):
                return
        client.socket.settimeout(5)
        deadline = time.monotonic() + 5
        expected = datetime.fromisoformat(selected).timestamp()
        while time.monotonic() < deadline:
            channel, packet = client.interleaved()
            if metadata and channel == metadata_channel:
                # The synthetic empty XML document fits in one RTP packet.
                assert packet[0] == 0x90 and packet[1] == (0x80 | metadata_payload)
                extension_size = (1 + int.from_bytes(packet[14:16], "big")) * 4
                assert etree.fromstring(packet[12 + extension_size:]).tag == f"{{{TT}}}MetadataStream"
                stamp = replay_timestamp(packet[12:12 + extension_size], client.sequence)
                if stamp != through.timestamp():
                    metadata_sides.add(stamp > through.timestamp())
            if channel != video:
                continue
            fragment, extension = jpeg_rtp(packet, payload, (1280, 720))
            if fragment != 0:
                continue
            seconds = replay_timestamp(extension, client.sequence)
            if expected is not None:
                assert expected - 0.02 <= seconds < expected + 1, (seconds, expected, extension)
                expected = None
            if through is None or seconds > through.timestamp():
                video_ready = True
            if video_ready and (not metadata or metadata_sides == {False, True}):
                return
        raise AssertionError("Replay did not deliver the requested coverage")
    finally:
        try:
            if session:
                client.socket.settimeout(3)
                client.request("TEARDOWN", uri, f"Session: {session}\r\n")
        except (OSError, EOFError):
            pass
        finally:
            client.socket.close()


def replay_timestamp(extension, sequence):
    assert extension[:2] == b"\xab\xac", extension
    assert extension[13] == sequence & 255
    seconds = int.from_bytes(extension[4:8], "big") - 2208988800
    return seconds + int.from_bytes(extension[8:12], "big") / 2**32


def rtsp_header(response, name):
    return re.search(rf"(?im)^{name}:[ \t]*([^\r\n]+)", response)[1]


def replay_play(client, uri, session, start, stop=None, *, immediate=False, rate_control=True,
                expected=200, on_interleaved=None):
    clock = f"{rtsp_clock(start)}-{rtsp_clock(stop) if stop else ''}"
    headers = f"Session: {session}\r\nRequire: onvif-replay\r\nRange: clock={clock}\r\n"
    if immediate:
        headers += "Immediate: yes\r\n"
    if not rate_control:
        headers += "Rate-Control: no\r\n"
    response, _ = client.request("PLAY", uri, headers, expected, on_interleaved=on_interleaved)
    assert int(rtsp_header(response, "CSeq")) == client.sequence
    if expected == 200:
        assert rtsp_header(response, "Session").split(";")[0] == session
        if not rate_control:
            assert rtsp_header(response, "Rate-Control") == "no"
        return {url: (int(seq), int(timestamp)) for url, seq, timestamp in
                re.findall(r"url=([^;,]+);seq=(\d+);rtptime=(\d+)", rtsp_header(response, "RTP-Info"))}


def check_replay_start(packet, extension, play_sequence, selected, info):
    stamp = replay_timestamp(extension, play_sequence)
    expected = datetime.fromisoformat(selected).timestamp()
    assert expected - 0.001 <= stamp < expected + 0.15, (stamp, expected)
    assert extension[12] & 0x20, extension
    assert (int.from_bytes(packet[2:4], "big"), int.from_bytes(packet[4:8], "big")) == info
    return stamp


def check_replay_labels(frames):
    for frame, payload, sequence in frames:
        first_sequence = int.from_bytes(frame[0][2:4], "big")
        for index, packet in enumerate(frame):
            assert int.from_bytes(packet[2:4], "big") == (first_sequence + index) % 65536
            assert packet[4:8] == frame[0][4:8], "RTP packets belong to different frames"
        _, extension = jpeg_rtp(frame[0], payload)
        stamp = replay_timestamp(extension, sequence)
        whole_second = int.from_bytes(extension[4:8], "big") - 2208988800
        (width, _), pixels = decode(frame, payload, full=True)
        size = (660, 54)
        actual = read_timestamp(crop(pixels, width, 0, 8, size), size)
        expected = datetime.fromtimestamp(whole_second, REPLAY_ZONE).strftime("%Y-%m-%d%H:%M:%S")
        assert actual == expected, (actual, expected, stamp)


def check_immediate_udp(soap, recording, *, rate_control=True):
    uri = replay_uri(soap, recording, "UDP")
    address = urlsplit(uri)
    receivers, port = udp_pair()
    try:
        client = Rtsp(address.hostname, address.port)
        try:
            _, sdp = client.request("DESCRIBE", uri, "Accept: application/sdp\r\n")
            media = re.split(rb"(?m)^m=", sdp)[1:]
            assert {section.split()[0] for section in media} == {b"video", b"audio", b"application"}
            video, = [section for section in media if section.startswith(b"video ")]
            track = uri + "/" + re.search(rb"(?m)^a=control:([^\r\n]+)", video)[1].decode()
            payload = jpeg_payload_type(sdp)
            response, _ = client.request("SETUP", track, "Require: onvif-replay\r\n"
                                         f"Transport: RTP/AVP;unicast;client_port={port}-{port + 1}\r\n")
            session = rtsp_header(response, "Session").split(";")[0]
            transport = rtsp_header(response, "Transport")
            assert f"client_port={port}-{port + 1}" in transport
            server_port = int(re.search(r"server_port=(\d+)-\d+", transport)[1])
            receivers[0].setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
            receivers[0].settimeout(3)

            def receive():
                packet, source = receivers[0].recvfrom(65536)
                assert source[1] == server_port, source
                fragment, extension = jpeg_rtp(packet, payload, (1280, 720))
                assert extension[:2] == b"\xab\xac", extension
                return packet, fragment, extension

            def frame_from(first):
                def packets():
                    yield first
                    while True:
                        yield receive()[0]
                frame = next(jpeg_frames(packets(), payload, (1280, 720)))
                assert frame[0] is first, "First replay JPEG was incomplete"
                return frame

            info = replay_play(client, uri, session, utc(0), rate_control=rate_control)
            assert set(info) == {track}
            old_sequence = client.sequence
            packet, fragment, extension = receive()
            assert fragment == 0
            initial = check_replay_start(packet, extension, old_sequence, utc(0), info[track])
            frames = [(frame_from(packet), payload, old_sequence)]
            started = time.monotonic()
            deadline = started + 10
            while time.monotonic() < deadline:
                packet, fragment, extension = receive()
                if fragment == 0 and replay_timestamp(extension, old_sequence) > initial + 5.2:
                    break
            else:
                raise TimeoutError("UDP replay did not pass the seek target")
            elapsed = time.monotonic() - started
            assert (elapsed >= 4.5) == rate_control, (rate_control, elapsed)

            deadline = time.monotonic() + 3
            info = replay_play(client, uri, session, utc(5), immediate=True, rate_control=rate_control)
            assert set(info) == {track}
            while True:
                assert time.monotonic() < deadline, "UDP replay did not switch before the initial range ended"
                packet, fragment, extension = receive()
                if extension[13] == client.sequence & 255:
                    break
                replay_timestamp(extension, old_sequence)
            assert fragment == 0
            start = check_replay_start(packet, extension, client.sequence, utc(5), info[track])
            frames.append((frame_from(packet), payload, client.sequence))
            while True:
                assert time.monotonic() < deadline, "UDP replay did not continue after the switch"
                packet, fragment, extension = receive()
                stamp = replay_timestamp(extension, client.sequence)
                if fragment == 0 and stamp > start + 0.15:
                    assert not extension[12] & 0x20
                    frames.append((frame_from(packet), payload, client.sequence))
                    break
            response, _ = client.request("TEARDOWN", uri, f"Session: {session}\r\n")
            assert int(rtsp_header(response, "CSeq")) == client.sequence
        finally:
            client.socket.close()
    finally:
        for receiver in receivers:
            receiver.close()
    check_replay_labels(frames)
    mode = "default pacing" if rate_control else "Rate-Control: no"
    print(f"PASS same-session immediate PLAY on the original video-only UDP transport with {mode}")


@dataclass(frozen=True)
class ReplayRtp:
    packet: bytes
    extension: bytes
    payload: bytes
    archive_ntp: int
    sequence: int
    marker: bool
    ssrc: int

    @classmethod
    def decode(cls, packet, payload_type):
        assert len(packet) >= 12 and packet[0] >> 6 == 2 and packet[0] & 16
        assert packet[1] & 127 == payload_type
        offset = 12 + 4 * (packet[0] & 15)
        end = offset + 4 + 4 * int.from_bytes(packet[offset+2:offset+4], "big")
        extension = packet[offset:end]
        assert len(extension) == 16 and extension[:2] == b"\xab\xac", extension
        padding = packet[-1] if packet[0] & 0x20 else 0
        assert padding <= len(packet) - end
        return cls(packet, extension, packet[end:len(packet)-padding],
                   int.from_bytes(extension[4:12], "big"), int.from_bytes(packet[2:4], "big"),
                   bool(packet[1] & 128), int.from_bytes(packet[8:12], "big"))


@dataclass(frozen=True)
class ReplayRtcp:
    packet_type: int
    packet: bytes
    bye_ssrcs: tuple[int, ...]


def compound_rtcp(packet):
    reports = []
    while packet:
        assert len(packet) >= 4 and packet[0] >> 6 == 2, packet
        count = packet[0] & 31
        length = 4 * (1 + int.from_bytes(packet[2:4], "big"))
        assert length <= len(packet), packet
        report = packet[:length]
        bye_ssrcs = ()
        if report[1] == 203:
            assert length >= 4 + count * 4, report
            bye_ssrcs = struct.unpack_from(f"!{count}I", report, 4)
        reports.append(ReplayRtcp(report[1], report, bye_ssrcs))
        packet = packet[length:]
    return tuple(reports)


def check_interleaved_packet_parser():
    stamp = 0xE1B65F8000000000
    extension = struct.pack("!HHQBBH", 0xABAC, 3, stamp, 0x20, 7, 0)
    video_ssrc, audio_ssrc = 0x10203040, 0x50607080
    first = bytes.fromhex("000000000001a05a") + b"jpeg start"
    last = bytes.fromhex("0000000a0001a05a") + b"jpeg end"
    for sequence, marker, payload in ((65535, False, first), (0, True, last)):
        packet = struct.pack("!BBHII", 0x90, 96 | (128 if marker else 0), sequence, 90000, video_ssrc)
        decoded = ReplayRtp.decode(packet + extension + payload, 96)
        assert (decoded.archive_ntp, decoded.sequence, decoded.marker, decoded.ssrc, decoded.payload) == (
            stamp, sequence, marker, video_ssrc, payload)
    audio = struct.pack("!BBHII", 0x91, 0, 98, 8000, audio_ssrc) + bytes(4)
    decoded = ReplayRtp.decode(audio + extension + bytes(160), 0)
    assert (decoded.archive_ntp, decoded.sequence, decoded.marker, decoded.ssrc, len(decoded.payload)) == (
        stamp, 98, False, audio_ssrc, 160)

    sr = struct.pack("!BBH6I", 0x80, 200, 6, audio_ssrc, 0, 0, 0, 1, 160)
    sdes = struct.pack("!BBHI", 0x81, 202, 2, audio_ssrc) + b"\x01\x01c\x00"
    bye = struct.pack("!BBHII", 0x82, 203, 2, audio_ssrc, video_ssrc)
    assert compound_rtcp(sr + sdes + bye) == (
        ReplayRtcp(200, sr, ()), ReplayRtcp(202, sdes, ()), ReplayRtcp(203, bye, (audio_ssrc, video_ssrc)))


class InterleavedReplay:
    def __init__(self, client, uri, rate_control, kinds):
        self.client = client
        self.uri = uri
        self.session = None
        self.pending = deque()
        self.tracks = {}
        self.clock_rates = {}
        self.sequence = None
        self.rate_control = rate_control
        self.sender_reports = 0
        client.socket.settimeout(4)
        _, sdp = client.request("DESCRIBE", uri, "Accept: application/sdp\r\n")
        for index, media in enumerate(re.split(rb"(?m)^m=", sdp)[1:]):
            kind, _, _, payload = media.splitlines()[0].split()
            if kind not in kinds:
                continue
            control = re.search(rb"(?m)^a=control:([^\r\n]+)", media)[1].decode()
            track = uri + "/" + control
            channel = index * 2
            headers = (f"Transport: RTP/AVP/TCP;unicast;interleaved={channel}-{channel + 1}\r\n"
                       "Require: onvif-replay\r\n")
            if self.session:
                headers += f"Session: {self.session}\r\n"
            response, _ = client.request("SETUP", track, headers)
            assert f"interleaved={channel}-{channel + 1}" in rtsp_header(response, "Transport")
            session = rtsp_header(response, "Session").split(";")[0]
            assert self.session is None or session == self.session
            self.session = session
            self.tracks[channel] = (track, kind, int(payload))
            mapping = re.search(rb"(?m)^a=rtpmap:" + payload + rb" [^/]+/(\d+)", media)
            self.clock_rates[channel] = int(mapping[1]) if mapping else {0: 8000, 8: 8000}[int(payload)]
        assert {kind for _, kind, _ in self.tracks.values()} == kinds

    def read_rtcp(self, channel, packet):
        assert channel - 1 in self.tracks, channel
        reports = compound_rtcp(packet)
        for report in reports:
            if not self.rate_control and report.packet_type == 200:
                assert len(report.packet) >= 28 and report.packet[8:20] == bytes(12), report.packet
                self.sender_reports += 1
        return reports

    def queue_interleaved(self, channel, packet):
        self.pending.append((channel, packet))

    def read_wire(self, deadline):
        if self.pending:
            channel, packet = self.pending.popleft()
        else:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("Timed out waiting for replay data")
            self.client.socket.settimeout(remaining)
            channel, packet = self.client.interleaved()
        if channel not in self.tracks:
            return channel, self.read_rtcp(channel, packet)
        _, kind, payload = self.tracks[channel]
        rtp = ReplayRtp.decode(packet, payload)
        if kind == b"application":
            assert etree.fromstring(rtp.payload).tag == f"{{{TT}}}MetadataStream"
        return channel, rtp

    def read(self, deadline):
        while time.monotonic() < deadline:
            channel, data = self.read_wire(deadline)
            if isinstance(data, ReplayRtp):
                return channel, data.packet, data.extension
        raise TimeoutError("Timed out waiting for replay RTP")

    def request_play(self, start, stop=None, *, immediate=False, expected=200):
        self.client.socket.settimeout(4)
        return replay_play(self.client, self.uri, self.session, start, stop, immediate=immediate,
                           rate_control=self.rate_control, expected=expected, on_interleaved=self.queue_interleaved)

    def play(self, start, stop=None, *, selected=None, immediate=False, label_frames=None):
        info = self.request_play(start, stop, immediate=immediate)
        assert set(info) == {track for track, _, _ in self.tracks.values()}
        self.rtp_info = info
        previous, self.sequence = self.sequence, self.client.sequence
        first = {}
        frame = []
        following = []
        deadline = time.monotonic() + 4
        while len(first) < len(self.tracks) or (frame and not frame[-1][1] & 128):
            assert time.monotonic() < deadline, "Missing replacement RTP track"
            channel, packet, extension = self.read(deadline)
            if channel not in first and previous is not None and extension[13] == previous & 255:
                continue
            if channel in first:
                replay_timestamp(extension, self.sequence)
                assert not extension[12] & 0x20, extension
                if frame and not frame[-1][1] & 128 and self.tracks[channel][1] == b"video":
                    frame.append(packet)
                elif label_frames is not None:
                    following.append((channel, packet))
                continue
            track, kind, payload = self.tracks[channel]
            if kind == b"video":
                assert jpeg_rtp(packet, payload, (1280, 720))[0] == 0
                if label_frames is not None:
                    frame.append(packet)
            first[channel] = check_replay_start(packet, extension, self.sequence, selected or start, info[track])
        if label_frames is not None:
            payload, = [payload for _, kind, payload in self.tracks.values() if kind == b"video"]
            label_frames.append((frame, payload, self.sequence))
            # Keep other tracks' packets read while completing the first JPEG.
            self.pending.extendleft(reversed(following))
        return first

    def video_frame(self, at_or_after=0):
        deadline = time.monotonic() + 4
        video, = [channel for channel, (_, kind, _) in self.tracks.items() if kind == b"video"]
        payload = self.tracks[video][2]

        def packets():
            while True:
                channel, packet, extension = self.read(deadline)
                if channel == video and replay_timestamp(extension, self.sequence) >= at_or_after:
                    yield packet

        return next(jpeg_frames(packets(), payload, (1280, 720))), payload, self.sequence

    def teardown(self):
        self.client.socket.settimeout(4)
        self.client.request("TEARDOWN", self.uri, f"Session: {self.session}\r\n",
                            on_interleaved=self.queue_interleaved)


@contextmanager
def interleaved_replay(uri, *, rate_control=True, kinds=frozenset({b"video", b"audio", b"application"})):
    address = urlsplit(uri)
    client = Rtsp(address.hostname, address.port)
    try:
        yield InterleavedReplay(client, uri, rate_control, kinds)
    finally:
        client.socket.close()


def check_immediate_tcp(soap, recording):
    uri = replay_uri(soap, recording)
    frames = []
    with interleaved_replay(uri) as primary, interleaved_replay(uri) as independent:
        assert primary.session != independent.session
        primary.play("2020-01-01T00:00:00.900000Z", label_frames=frames)
        frames.append(primary.video_frame(datetime.fromisoformat(utc(1)).timestamp()))
        independent.client.sequence += 256 + 20
        start = independent.play(utc(2), label_frames=frames)
        primary.play(utc(5), immediate=True, label_frames=frames)
        primary.play(utc(5), immediate=True, label_frames=frames)
        primary.play(utc(1), immediate=True, label_frames=frames)
        frames.append(independent.video_frame())
        deadline = time.monotonic() + 4
        continued = set()
        while len(continued) < len(independent.tracks):
            assert time.monotonic() < deadline, "Second replay session stopped after first session's seek"
            channel, _, extension = independent.read(deadline)
            stamp = replay_timestamp(extension, independent.sequence)
            assert start[channel] <= stamp < datetime.fromisoformat(utc(10)).timestamp()
            assert not extension[12] & 0x20, extension
            if stamp > start[channel]:
                continued.add(channel)
        primary.teardown()
        independent.teardown()
    check_replay_labels(frames)
    print("PASS interleaved Video, Audio, and Metadata switch, repeated range, and independent session")


def check_immediate_ranges(soap, recording):
    uri = replay_uri(soap, recording)
    frames = []
    with interleaved_replay(uri) as replay:
        initial = replay.play(utc(1), label_frames=frames)
        replay.request_play(utc(11), utc(14), immediate=True, expected=457)
        replay.pending.clear()  # Observe packets sent after the error reply.
        continued = set()
        deadline = time.monotonic() + 4
        while len(continued) < len(replay.tracks):
            channel, _, extension = replay.read(deadline)
            stamp = replay_timestamp(extension, replay.sequence)
            assert initial[channel] <= stamp < datetime.fromisoformat(utc(10)).timestamp()
            assert not extension[12] & 0x20, extension
            if stamp >= initial[channel] + 0.1:
                continued.add(channel)

        # The request starts in a gap. The next fragment spans 15–25 seconds.
        frames.append(replay.video_frame())
        latest = replay.play(utc(12), utc(17), selected=utc(15), immediate=True, label_frames=frames)
        end = datetime.fromisoformat(utc(17)).timestamp()
        deadline = time.monotonic() + 3.5
        try:
            while True:
                channel, _, extension = replay.read(deadline)
                stamp = replay_timestamp(extension, replay.sequence)
                assert latest[channel] <= stamp <= end, (channel, stamp, end)
                latest[channel] = stamp
        except TimeoutError:
            pass
        video, = [channel for channel, (_, kind, _) in replay.tracks.items() if kind == b"video"]
        assert end - 0.15 <= latest[video] <= end, latest
        replay.teardown()
    check_replay_labels(frames)
    print("PASS immediate 457 preserves replay, and bounded gap switch stops at the requested end")


def check_unpaced_tcp(soap, recording):
    uri = replay_uri(soap, recording)
    frames = []
    with interleaved_replay(uri, rate_control=False) as replay:
        initial = replay.play(utc(1), label_frames=frames)
        replay.request_play(utc(11), utc(14), immediate=True, expected=457)
        replay.pending.clear()
        deadline = time.monotonic() + 4
        while True:
            channel, _, extension = replay.read(deadline)
            stamp = replay_timestamp(extension, replay.sequence)
            assert initial[channel] <= stamp < datetime.fromisoformat(utc(10)).timestamp()
            assert not extension[12] & 0x20, extension
            if replay.tracks[channel][1] == b"video" and stamp >= initial[channel] + 0.1:
                break

        started = time.monotonic()
        initial = replay.play(utc(5), immediate=True, label_frames=frames)
        deadline = started + 4
        sampled = set()
        while sampled != replay.tracks.keys():
            channel, packet, extension = replay.read(deadline)
            stamp = replay_timestamp(extension, replay.sequence)
            assert not extension[12] & 0x20, extension
            track, kind, _ = replay.tracks[channel]
            elapsed = stamp - initial[channel]
            assert elapsed >= 0
            rtp_start = replay.rtp_info[track][1]
            ticks = (int.from_bytes(packet[4:8], "big") - rtp_start) % 2**32
            assert abs(ticks - elapsed * replay.clock_rates[channel]) <= 2, (track, ticks, elapsed)
            if kind == b"video" and channel not in sampled and elapsed >= 3:
                assert time.monotonic() - started < 2.75, "Interleaved replay is still paced"
                sampled.add(channel)
            elif kind != b"video" and elapsed >= 1:
                sampled.add(channel)
        replay.teardown()
        print(f"PASS unpaced interleaved seek, per-track RTP clocks, and 457 continuity "
              f"({replay.sender_reports} RTCP Sender Reports checked)")
    check_replay_labels(frames)


def start_slow_replay(replay):
    replay.client.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 32768)
    replay.request_play(utc(0))
    time.sleep(0.35)


def check_slow_immediate_tcp(uri):
    with interleaved_replay(uri, rate_control=False) as replay:
        start_slow_replay(replay)
        original = replay.client.sequence
        replay.request_play(utc(11), utc(14), immediate=True, expected=457)
        replay.pending.clear()  # These packets preceded the 457 on the wire.
        _, _, extension = replay.read(time.monotonic() + 4)
        replay_timestamp(extension, original)
        assert not extension[12] & 0x20

        time.sleep(0.35)
        replacement = replay.request_play(utc(2), utc(9), immediate=True)
        queued = [ReplayRtp.decode(packet, replay.tracks[channel][2])
                  for channel, packet in replay.pending if channel in replay.tracks]
        assert queued, "The slow client did not encounter queued old media"
        assert all(packet.extension[13] == original & 255 for packet in queued)
        replay.pending.clear()  # The response separates these packets from the replacement.
        first = set()
        deadline = time.monotonic() + 4
        while first != replay.tracks.keys():
            channel, packet, extension = replay.read(deadline)
            replay_timestamp(extension, replay.client.sequence)
            if channel in first:
                assert not extension[12] & 0x20
            else:
                track = replay.tracks[channel][0]
                check_replay_start(packet, extension, replay.client.sequence, utc(2), replacement[track])
                first.add(channel)
        replay.teardown()
    print("PASS slow TCP client sees only replacement PLAY media after the response, and 457 preserves delivery")


def check_backpressure_cancellation(uri):
    with interleaved_replay(uri, rate_control=False) as independent:
        independent.play(utc(15))
        with interleaved_replay(uri, rate_control=False) as slow:
            start_slow_replay(slow)
            slow.client.request("PAUSE", uri, f"Session: {slow.session}\r\n",
                                on_interleaved=slow.queue_interleaved)
            assert any(channel in slow.tracks for channel, _ in slow.pending), "Expected queued RTP before PAUSE"
            slow.pending.clear()
            deadline = time.monotonic() + 0.3
            try:
                while True:
                    _, packet = slow.read_wire(deadline)
                    assert not isinstance(packet, ReplayRtp), "RTP arrived after PAUSE"
            except TimeoutError:
                pass
            slow.play(utc(2))
            time.sleep(0.35)
            slow.teardown()
        independent.play(utc(16), immediate=True)
        independent.video_frame(datetime.fromisoformat(utc(16)).timestamp() + 0.25)
        with interleaved_replay(uri, rate_control=False) as disconnected:
            start_slow_replay(disconnected)
        independent.play(utc(17), immediate=True)
        independent.video_frame(datetime.fromisoformat(utc(17)).timestamp() + 0.25)
        independent.teardown()
    print("PASS backpressured PAUSE, resume, TEARDOWN, and disconnect with independent replay")


def check_finite_replay(soap, binary, directory):
    config = directory / "finite-replay"
    topology = configure_recordings(config)
    media = topology["channels"][0]["media"]
    profile = media["MediaProfiles"][0]
    profile["Metadata"] = ""
    (config / "channels.config").write_text(json.dumps(topology))
    common = config / "common.config"
    settings = json.loads(common.read_text())
    settings["recording"]["initialize_archive"] = False
    common.write_text(json.dumps(settings))
    video, = [item for item in media["VideoEncoder"] if item["token"] == profile["VideoEncoder"]]
    fps = int(video["RateControl"]["FrameRateLimit"])
    with running(binary, config, directory / "finite-replay.log") as process:
        fill(0, end=6, template={"kind": "continuous"})
        entry = jobs()["Channel0"]
        span, = entry["coverage"]
        start = datetime.fromisoformat(span["start"])
        end = datetime.fromisoformat(span["end"])
        uri = replay_uri(soap, entry["recording"])
        check_finite_tcp(uri, start, end, end + timedelta(seconds=1), fps)
        check_finite_tcp(uri, start, end, start + timedelta(seconds=3), fps)
        check_paced_tcp(uri, start.isoformat())
        check_unpaced_udp_order(replay_uri(soap, entry["recording"], "UDP"), start)
        with interleaved_replay(uri, rate_control=False, kinds={b"video"}) as replay:
            replay.play(start.isoformat())
            frame, payload, sequence = replay.video_frame(end.timestamp() - 1.1 / fps)
            assert replay_timestamp(jpeg_rtp(frame[0], payload)[1], sequence) < end.timestamp()
            replay.teardown()
        print("PASS video-only SETUP reaches the end of the A/V archive")
        fill(0, end=30, template={"kind": "continuous"})
        with interleaved_replay(uri, rate_control=False, kinds={b"video", b"audio"}) as replay:
            start_slow_replay(replay)
            process.terminate()
            assert process.wait(timeout=10) == 0
        print("PASS shutdown joins the replay producers and dispatcher with a slow TCP client")

    archive_path = config / "recording_archive.json"
    archive = json.loads(archive_path.read_text())
    recording, = [item for item in archive["recordings"] if item["token"] == entry["recording"]]
    audio, = [track for track in recording["tracks"] if track["type"] == "Audio"]
    epoch = datetime(1970, 1, 1, tzinfo=timezone.utc)
    audio["history"][0]["start"] = str((start + timedelta(seconds=15) - epoch) // timedelta(microseconds=1))
    archive_path.write_text(json.dumps(archive))
    with running(binary, config, directory / "finite-replay-unavailable.log"):
        uri = replay_uri(soap, entry["recording"])
        with interleaved_replay(uri, rate_control=False, kinds={b"video", b"audio"}) as replay:
            replay.request_play(start.isoformat(), end.isoformat())
            deadline = time.monotonic() + 4
            while True:
                channel, packet, extension = replay.read(deadline)
                assert replay.tracks[channel][1] == b"video", "Audio arrived outside its coverage"
                if packet[1] & 128 and replay_timestamp(extension, replay.client.sequence) >= end.timestamp() - 1.1 / fps:
                    break
            replay.teardown()
    print("PASS a negotiated track with no coverage in the range cannot hold back video")


def check_finite_tcp(uri, start, end, requested_end, fps):
    with interleaved_replay(uri, rate_control=False, kinds={b"video", b"audio"}) as replay:
        video_channel, = [channel for channel, (_, kind, _) in replay.tracks.items() if kind == b"video"]
        audio_channel, = [channel for channel, (_, kind, _) in replay.tracks.items() if kind == b"audio"]
        assert replay.tracks[audio_channel][2] == 0
        started = time.monotonic()
        response, _ = replay.client.request(
            "PLAY", uri, f"Session: {replay.session}\r\nRequire: onvif-replay\r\nRate-Control: no\r\n"
            f"Range: clock={rtsp_clock(start.isoformat())}-{rtsp_clock(requested_end.isoformat())}\r\n",
            on_interleaved=replay.queue_interleaved)
        assert rtsp_header(response, "Rate-Control") == "no"
        npt = re.fullmatch(r"npt=([\d.]+)-([\d.]+)", rtsp_header(response, "Range"))
        assert npt, response
        duration = float(npt[2]) - float(npt[1])
        assert float(npt[1]) == 0 and duration == (min(end, requested_end) - start).total_seconds(), response
        frames = math.ceil(duration * fps)
        audio_rate = replay.clock_rates[audio_channel]
        audio_samples = round(duration * audio_rate)
        last_stamp = 0
        track_sequence = {}
        ssrcs = {}
        video_frames = samples = 0
        deadline = time.monotonic() + 10
        archive_boundary = requested_end >= end
        byes = set()
        while True:
            try:
                channel, packet = replay.read_wire(deadline)
            except (TimeoutError, EOFError):
                break
            complete = video_frames == frames and samples >= audio_samples
            if not isinstance(packet, ReplayRtp):
                for report in packet:
                    for ssrc in report.bye_ssrcs:
                        assert ssrc == ssrcs.get(channel - 1), (channel, ssrc, ssrcs)
                        byes.add(ssrc)
                        assert complete, ("Early BYE", channel, ssrc, video_frames, frames, samples, audio_samples)
                continue
            assert packet.archive_ntp >= last_stamp, ("Archive RTP order", channel, packet.archive_ntp, last_stamp)
            last_stamp = packet.archive_ntp
            if channel in track_sequence:
                assert packet.sequence == (track_sequence[channel] + 1) % 65536
            track_sequence[channel] = packet.sequence
            assert ssrcs.setdefault(channel, packet.ssrc) == packet.ssrc
            stamp = replay_timestamp(packet.extension, replay.client.sequence)
            if channel == video_channel:
                first_fragment = int.from_bytes(packet.payload[1:4], "big") == 0
                terminal = first_fragment and video_frames == frames - 1
                assert abs(stamp - (start.timestamp() + video_frames / fps)) < 0.000002
                video_frames += int(packet.marker)
            else:
                assert channel == audio_channel
                assert abs(stamp - (start.timestamp() + samples / audio_rate)) < 0.000002
                samples += len(packet.payload)
                terminal = samples == audio_samples
            flags = packet.extension[12]
            assert bool(flags & 0x10) == terminal, (channel, stamp, flags)
            assert bool(flags & 0x40) == (terminal and archive_boundary), (channel, stamp, flags)
            if not complete and video_frames == frames and samples >= audio_samples:
                assert time.monotonic() - started < duration, "Unpaced TCP replay ran at the media clock rate"
                deadline = min(deadline, time.monotonic() + 3)
        assert video_frames == frames, (video_frames, frames)
        assert samples == audio_samples, (samples, audio_samples)
        replay.teardown()
        assert replay.sender_reports, "No unpaced RTCP Sender Report was received"
        print(f"PASS finite unpaced JPEG and PCMU replay ({replay.sender_reports} zero-time SRs, "
              f"{len(byes)} terminal BYEs, archive boundary {archive_boundary})")


def check_paced_tcp(uri, start):
    with interleaved_replay(uri, kinds={b"video", b"audio"}) as replay:
        started = time.monotonic()
        first = replay.play(start)
        video, = [channel for channel, (_, kind, _) in replay.tracks.items() if kind == b"video"]
        while True:
            channel, _, extension = replay.read(started + 5)
            if channel == video and replay_timestamp(extension, replay.sequence) - first[video] >= 1.5:
                break
        assert time.monotonic() - started >= 1.35, "Paced TCP replay ran faster than real time"
        replay.teardown()
    print("PASS aggregate paced TCP replay follows the media clock")


def check_unpaced_udp_order(uri, start):
    address = urlsplit(uri)
    client = Rtsp(address.hostname, address.port)
    receivers, port = udp_pair()
    # One receiving socket preserves the order in which the Linux loopback
    # delivers the datagrams from the two negotiated source ports.
    rtp = receivers[0]
    rtp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
    rtp.settimeout(4)
    try:
        _, sdp = client.request("DESCRIBE", uri, "Accept: application/sdp\r\n")
        tracks = {}
        session = None
        for media in re.split(rb"(?m)^m=", sdp)[1:]:
            kind, _, _, payload = media.splitlines()[0].split()
            control = re.search(rb"(?m)^a=control:([^\r\n]+)", media)[1].decode()
            headers = f"Require: onvif-replay\r\nTransport: RTP/AVP;unicast;client_port={port}-{port + 1}\r\n"
            if session:
                headers += f"Session: {session}\r\n"
            response, _ = client.request("SETUP", uri + "/" + control, headers)
            session = rtsp_header(response, "Session").split(";")[0]
            server_port = int(re.search(r"server_port=(\d+)-\d+", rtsp_header(response, "Transport"))[1])
            tracks[server_port] = kind, int(payload)
        assert {kind for kind, _ in tracks.values()} == {b"video", b"audio"}
        replay_play(client, uri, session, start.isoformat(), rate_control=False)
        last_stamp = 0
        advanced = set()
        while advanced != {b"video", b"audio"}:
            payload, source = rtp.recvfrom(65536)
            kind, payload_type = tracks[source[1]]
            packet = ReplayRtp.decode(payload, payload_type)
            assert packet.archive_ntp >= last_stamp, (kind, packet.archive_ntp, last_stamp)
            last_stamp = packet.archive_ntp
            if replay_timestamp(packet.extension, client.sequence) >= start.timestamp() + 1:
                advanced.add(kind)
        client.request("TEARDOWN", uri, f"Session: {session}\r\n")
    finally:
        client.socket.close()
        for receiver in receivers:
            receiver.close()
    print("PASS aggregate unpaced UDP submission order observed on loopback")


def check_replay_label_without_live_osds(soap, recording):
    from media2_osd_smoke import delete_osd, osds

    start = "2020-07-01T00:00:00Z"
    admin({"action": "fill", "channels": [{"channel": "Channel0", "profile": "ProfileToken0"}],
           "start": start, "end": "2020-07-01T00:00:15Z", "template": {"kind": "continuous"}})
    uri = replay_uri(soap, recording)
    frames = []
    with interleaved_replay(uri) as opened:
        opened.play(start, label_frames=frames)
        overlays = osds()
        assert overlays
        for overlay in overlays:
            delete_osd(overlay.get("token"))
        assert not osds()
        frames.append(opened.video_frame(datetime.fromisoformat(start).timestamp() + 2))
        opened.play(start, immediate=True, label_frames=frames)
        opened.teardown()
    with interleaved_replay(uri) as fresh:
        fresh.play(start, label_frames=frames)
        fresh.teardown()
    check_replay_labels(frames)
    print("PASS replay frame labels use historical local time and survive removal of live OSDs")


def check_replay(soap, first, other):
    check_immediate_udp(soap, first, rate_control=False)
    check_immediate_udp(soap, first)
    check_immediate_tcp(soap, first)
    check_immediate_ranges(soap, first)
    check_unpaced_tcp(soap, first)
    uri = replay_uri(soap, first)
    check_slow_immediate_tcp(uri)
    check_backpressure_cancellation(uri)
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
    # All SOAP and admin helpers below target this fixed loopback port.
    # Refuse to send fixture mutations to a server left running there.
    try:
        existing = socket.create_connection(("127.0.0.1", 8080), timeout=0.25)
    except ConnectionRefusedError:
        pass
    else:
        existing.close()
        raise RuntimeError("The recording storage smoke test needs an unused loopback HTTP port 8080")
    with log.open("w+") as output:
        environment = {**os.environ, "TZ": REPLAY_ZONE.key}
        process = subprocess.Popen([str(binary.resolve()), str(config)], stdout=output, stderr=subprocess.STDOUT,
                                   env=environment)
        try:
            wait(process)
            yield process
        except BaseException:
            output.seek(0)
            print("".join(output.readlines()[-160:]))
            raise
        finally:
            process.terminate()
            process.wait(timeout=10)


def await_recording_change(read, ready):
    deadline = time.monotonic() + 5
    while True:
        result = read()
        if ready(result):
            return result
        assert time.monotonic() < deadline, "Expected recording coverage did not appear"
        time.sleep(0.05)


def check_active_coverage(soap, startup, recordings):
    def lookup(token):
        return soap("GetRecordingInformation", field("RecordingToken", token))[0]

    def latest(info):
        end, = values(info, "LatestRecording")
        tracks = values(info, "DataTo")
        assert tracks and set(tracks) == {end}
        return datetime.fromisoformat(end)

    token = recordings["Channel0"]["recording"]
    await_recording_change(lambda: latest(lookup(token)), lambda end: end > startup)
    for _ in range(10):
        direct = lookup(token)
        published = latest(direct)
        results = [recording_page(soap, find_recordings(soap, selectors(token)), minimum=minimum)
                   for minimum in (1, 100000)]
        summary = soap("GetRecordingSummary")
        media = coverage(soap, token, startup.isoformat())
        if latest(lookup(token)) == published:
            break
    else:
        raise AssertionError("Could not compare active Search responses within one publication interval")
    assert published - startup >= timedelta(seconds=1)
    assert (published - startup) % timedelta(seconds=1) == timedelta(0)
    assert datetime.fromisoformat(values(summary, "DataUntil")[0]) == published
    assert datetime.fromisoformat(values(media, "Until")[0]) == published
    assert {datetime.fromisoformat(value) for value in values(media, "DataTo")} == {published}
    for state, items in results:
        assert state == "Completed" and len(items) == 1
        assert information_signature(items[0]) == information_signature(direct)

    snapshot = find_recordings(soap)
    state, first_page = recording_page(soap, snapshot, maximum=1)
    assert state == "Searching" and len(first_page) == 1
    captured = latest(first_page[0])
    await_recording_change(lambda: latest(lookup(token)), lambda end: end > captured)
    state, rest = recording_page(soap, snapshot)
    assert state == "Completed" and len(rest) == len(recordings) - 1
    assert all(latest(item) == captured for item in rest)
    assert {values(item, "RecordingToken")[0] for item in first_page + rest} == {
        entry["recording"] for entry in recordings.values()}
    state, fresh = recording_page(soap, find_recordings(soap, selectors(token)))
    assert state == "Completed" and len(fresh) == 1 and latest(fresh[0]) > captured
    print("PASS active coverage is consistent within a publication interval and stable across pages")


def configure_recordings(config):
    configure(config, True)
    topology_path = config / "channels.config"
    topology = json.loads(topology_path.read_text())
    second_channel = topology["channels"][1]["media"]
    profile = second_channel["MediaProfiles"][0]
    profile["Metadata"] = second_channel["Metadata"][0]["token"]
    profile.pop("AudioSource")
    profile.pop("AudioEncoder")
    topology["channels"][2]["media"]["MediaProfiles"][0]["Metadata"] = ""
    topology_path.write_text(json.dumps(topology))
    (config / "discovery.config").write_text(json.dumps({"enabled": False}))
    (config / "recording_archive.json").unlink(missing_ok=True)
    return topology


def check_initial_metadata(soap, recordings, saved):
    control = {values(item, "RecordingToken")[0]: item for item in soap("GetRecordings", service="recording")}
    expected = {}
    for channel, tracks in RECORDING_TRACKS.items():
        token = recordings[channel]["recording"]
        info = soap("GetRecordingInformation", field("RecordingToken", token))
        assert track_identities(control[token]) == track_identities(info) == {(track, track) for track in tracks}
        assert saved[channel]["source"]["metadata"] == str("Metadata" in tracks).lower()
        if "Metadata" in tracks:
            expected[token] = track_identities(info)
    for predicate in (METADATA_FILTER, f"{VIDEO_FILTER} and {METADATA_FILTER}"):
        state, found = recording_page(soap, find_recordings(soap, recording_filter(predicate)))
        assert state == "Completed" and len(found) == len(expected)
        assert {values(item, "RecordingToken")[0]: track_identities(item) for item in found} == expected


def check_shipped_profile(soap):
    profile, = soap("GetProfile", field("ProfileToken", "ProfileToken0"), service="media")
    assert profile.find(f"{{{TT}}}MetadataConfiguration").get("token") == "MetadataToken0"
    profile, = soap("GetProfiles", field("Token", "ProfileToken0") + field("Type", "Metadata"), service="media2")
    assert profile.find(f".//{{{SERVICE['media2']}}}Metadata").get("token") == "MetadataToken0"


def check_shipped_archive(args, soap, directory):
    config = directory / "shipped"
    shutil.copytree(ROOT / "server_configs", config, ignore=shutil.ignore_patterns("recording_archive.json"))
    common = config / "common.config"
    settings = json.loads(common.read_text())
    settings["authentication"] = "none"
    common.write_text(json.dumps(settings))
    archive = config / "recording_archive.json"
    before = datetime.now(timezone.utc)
    with running(args.binary, config, directory / "shipped.log"):
        check_shipped_profile(soap)
        if not args.search_only:
            response = soap("GetStreamUri", field("Protocol", "RTSP") + field("ProfileToken", "ProfileToken0"),
                            service="media2")
            address = urlsplit(values(response, "Uri")[0])
            receiver = Receiver(address.hostname, address.port, address.path.lstrip("/"), "tcp", mode="all")
            try:
                deadline = time.monotonic() + 10
                while receiver.seen_media != {"video", "audio", "application"} and time.monotonic() < deadline:
                    receiver.packet()
                assert receiver.seen_media == {"video", "audio", "application"}
            finally:
                receiver.close()
            print("PASS shipped Media and Media2 Metadata association, live SDP, and Video, Audio and Metadata RTP")

        recordings = jobs()
        assert set(recordings) == {"Channel0"}
        entry = recordings["Channel0"]
        assert entry["profile"] == "ProfileToken0" and entry["mode"] == "Active"
        saved = saved_channels(archive)
        history, current = saved["Channel0"]["intervals"]
        assert history["end"] == current["start"]
        epoch = datetime(1970, 1, 1, tzinfo=timezone.utc)
        startup = epoch + timedelta(microseconds=int(history["end"]))
        assert before <= startup <= datetime.now(timezone.utc)
        initial = startup - timedelta(days=1)
        assert epoch + timedelta(microseconds=int(history["start"])) == initial

        token = entry["recording"]
        def lookup():
            return soap("GetRecordingInformation", field("RecordingToken", token))[0]

        through = startup + timedelta(seconds=2)
        info = await_recording_change(
            lookup, lambda item: datetime.fromisoformat(values(item, "LatestRecording")[0]) >= through)
        control, = soap("GetRecordings", service="recording")
        assert values(control, "RecordingToken") == [token]
        assert track_identities(control) == track_identities(info) == {
            (track, track) for track in RECORDING_TRACKS["Channel0"]}
        assert datetime.fromisoformat(values(info, "EarliestRecording")[0]) == initial
        if not args.search_only:
            begin = (startup - timedelta(milliseconds=250)).isoformat()
            play(replay_uri(soap, token), begin, through.isoformat(), begin, through=startup, metadata=True)
            print("PASS shipped archive has 24 hours of initial coverage and replays Metadata across startup")


def check_saved_audio_video_archive(args, soap, directory):
    config = directory / "saved-audio-video"
    configure_recordings(config)
    path = config / "channels.config"
    topology = json.loads(path.read_text())
    profiles = topology["channels"][0]["media"]["MediaProfiles"]
    metadata = profiles[0]["Metadata"]
    profiles[0]["Metadata"] = ""
    topology["channels"] = topology["channels"][:1]
    path.write_text(json.dumps(topology))
    archive = config / "recording_archive.json"
    with running(args.binary, config, directory / "saved-audio-video.log"):
        admin({"action": "stop", "channel": "Channel0"})
        entry = jobs()["Channel0"]
        saved = json.loads(archive.read_text())["recordings"]

    profiles[0]["Metadata"] = metadata
    path.write_text(json.dumps(topology))
    with running(args.binary, config, directory / "saved-audio-video-restart.log"):
        check_shipped_profile(soap)
        assert jobs() == {"Channel0": entry}
        assert json.loads(archive.read_text())["recordings"] == saved
        token = entry["recording"]
        control, = soap("GetRecordings", service="recording")
        assert values(control, "RecordingToken") == [token]
        assert track_identities(control) == {("Audio", "Audio"), ("Video", "Video")}
        job, = soap("GetRecordingJobs", service="recording")
        assert values(job, "JobToken") == [entry["job"]]
        for expression in (METADATA_FILTER, f"{VIDEO_FILTER} and {METADATA_FILTER}"):
            assert recording_page(soap, find_recordings(soap, recording_filter(expression))) == ("Completed", [])
        for expression in (VIDEO_FILTER, AUDIO_FILTER, f"{VIDEO_FILTER} and {AUDIO_FILTER}"):
            state, hits = recording_page(soap, find_recordings(soap, recording_filter(expression)))
            assert state == "Completed" and len(hits) == 1
            assert values(hits[0], "RecordingToken") == [token]
            assert track_identities(hits[0]) == track_identities(control)
        print("PASS upgrade preserves saved Video and Audio descriptors, coverage and tokens, and track filtering")


def check_initial_archive(args, soap, directory):
    config = directory / "initial"
    topology = configure_recordings(config)
    archive = config / "recording_archive.json"
    profiles = {channel["token"]: channel["media"]["MediaProfiles"][0]["token"]
                for channel in topology["channels"]}
    before = datetime.now(timezone.utc)
    with running(args.binary, config, directory / "initial.log"):
        initial = jobs()
        assert initial.keys() == profiles.keys()
        assert {channel: (entry["profile"], entry["mode"]) for channel, entry in initial.items()} == {
            channel: (profile, "Active") for channel, profile in profiles.items()}
        job_list = soap("GetRecordingJobs", service="recording")
        for item in job_list:
            job, = values(item, "JobToken")
            entry = next(entry for entry in initial.values() if entry["job"] == job)
            assert values(item, "Mode") == ["Active"]
            assert values(item, "Token") == [entry["profile"]]
        assert len(job_list) == len(profiles)
        saved = saved_channels(archive)
        boundary, = {int(entry["intervals"][0]["end"]) for entry in saved.values()}
        epoch = datetime(1970, 1, 1, tzinfo=timezone.utc)
        startup = epoch + timedelta(microseconds=boundary)
        assert before <= startup <= datetime.now(timezone.utc)
        first_frame = startup - timedelta(days=1)
        check_active_coverage(soap, startup, initial)
        check_initial_metadata(soap, initial, saved)
        for channel, entry in initial.items():
            history, open_interval = saved[channel]["intervals"]
            assert int(history["start"]) == boundary - 86_400_000_000
            assert int(open_interval["start"]) == boundary and "end" not in open_interval
            mode, = saved[channel]["modeHistory"]
            assert int(mode["time"]) == boundary and mode["active"] == "true"
            info = soap("GetRecordingInformation", field("RecordingToken", entry["recording"]))
            assert datetime.fromisoformat(values(info, "EarliestRecording")[0]) == first_frame
            assert datetime.fromisoformat(values(info, "LatestRecording")[0]) > startup
        if not args.search_only:
            uri = replay_uri(soap, initial["Channel0"]["recording"])
            begin = (startup - timedelta(milliseconds=100)).isoformat()
            play(uri, begin, (startup + timedelta(milliseconds=200)).isoformat(), begin, through=startup)
            assert values(coverage(soap, initial["Channel0"]["recording"], startup.isoformat()), "TrackToken")
        before_stop = datetime.now(timezone.utc)
        for channel in ("Channel0", "Channel1"):
            admin({"action": "stop", "channel": channel})
        after_stop = datetime.now(timezone.utc)
        committed = saved_channels(archive)
        for channel in ("Channel0", "Channel1"):
            end = epoch + timedelta(microseconds=int(committed[channel]["intervals"][-1]["end"]))
            assert before_stop <= end <= after_stop
            info = soap("GetRecordingInformation", field("RecordingToken", initial[channel]["recording"]))
            assert values(info, "RecordingStatus") == ["Stopped"]
            assert {datetime.fromisoformat(value) for value in values(info, "LatestRecording") +
                    values(info, "DataTo")} == {end}
        admin({"action": "clear", "channel": "Channel1"})
        stopped = jobs()
    with running(args.binary, config, directory / "initial-restart.log"):
        restored = jobs()
        control = {values(item, "RecordingToken")[0]: item for item in soap("GetRecordings", service="recording")}
        for channel, entry in restored.items():
            assert track_identities(control[entry["recording"]]) == {(track, track) for track in RECORDING_TRACKS[channel]}
        for channel in ("Channel0", "Channel1"):
            assert restored[channel] == stopped[channel]
        assert not restored["Channel1"]["coverage"]
        resumed = restored["Channel2"]
        assert resumed["mode"] == "Active" and resumed["job"] == initial["Channel2"]["job"]
        assert resumed["coverage"][0]["start"] == initial["Channel2"]["coverage"][0]["start"]
    print("PASS initial 24-hour coverage, saved Metadata tracks and predicates, and persisted stop and clear")


def main(args):
    check_interleaved_packet_parser()
    soap = Soap(args.contract)
    with tempfile.TemporaryDirectory(prefix="onvif-recording-storage-") as temporary:
        directory = Path(temporary)
        check_shipped_archive(args, soap, directory)
        check_saved_audio_video_archive(args, soap, directory)
        if not args.search_only:
            check_finite_replay(soap, args.binary, directory)
        check_initial_archive(args, soap, directory)
        config = directory / "configs"
        configure_recordings(config)
        common = config / "common.config"
        settings = json.loads(common.read_text())
        settings["recording"]["initialize_archive"] = False
        common.write_text(json.dumps(settings))
        check_disabled_services(args.binary, soap, config, directory)
        with running(args.binary, config, directory / "search.log"):
            check_empty_archive(soap)
            assert not (config / "recording_archive.json").exists()
            check_capabilities(soap)
            prepared = prepare_archive(soap)
            check_recording_search(soap, prepared)
            check_recording_sessions(soap, prepared)
            descriptions = archive_topics(soap)
            check_event_bounds(soap, descriptions)
            check_event_renewal(soap, prepared)
            first, other = check_search(soap, prepared)
            check_mode_history(soap, first, descriptions)
            if args.search_only:
                return
            check_replay(soap, first, other)
            check_replay_label_without_live_osds(soap, first)
            fill(1)
            before = jobs()
            job_mode(soap, before["Channel0"]["job"], "Active")
            time.sleep(0.1)
        restart = datetime.now(timezone.utc)
        with running(args.binary, config, directory / "restart.log"):
            restored = await_recording_change(
                jobs, lambda current: datetime.fromisoformat(current["Channel0"]["coverage"][-1]["start"]) >= restart)
            assert restored["Channel0"]["mode"] == "Active"
            assert restored["Channel0"]["recording"] == first
            assert restored["Channel0"]["job"] == before["Channel0"]["job"]
            assert restored["Channel0"]["coverage"][:2] == before["Channel0"]["coverage"][:2]
            assert restored["Channel1"] == before["Channel1"]
            latest = restored["Channel0"]["coverage"][-1]
            assert datetime.fromisoformat(latest["start"]) >= restart
            assert values(coverage(soap, first, latest["start"]), "TrackToken")
            history = page(soap, search(soap, utc(0), utc(42), scope=selectors(first), filters=topic()))
            assert sorted({second(unpack(event)[2]) for event in history}) == [0, 10, 15, 25]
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
