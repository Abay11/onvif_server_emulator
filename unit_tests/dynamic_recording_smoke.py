#!/usr/bin/env python3
"""Exercise dynamic Recording Control and Receiver SOAP using the pinned ONVIF contract."""
import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import ipaddress
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import threading
import time
from urllib.parse import urlsplit
from xml.sax.saxutils import escape

from lxml import etree

from event_delivery_smoke import (
    A, CONCRETE_SET, E, S, T, TOPICS, W, call as event_call,
    check_filter_dialects, check_filter_faults, pull, topic_filter,
)
from network_smoke import Rtsp
from recording_storage_smoke import (
    ROOT, SERVICE, TT, Soap, coverage, field, find_recordings, job_mode, page, recording_page,
    replay_uri, request, rtsp_clock, running, search, selectors, topic, values,
)

VIDEO_MAPPING = "<tt:Tracks><tt:SourceTag>Video</tt:SourceTag><tt:Destination>VIDEO001</tt:Destination></tt:Tracks>"


def configuration(name, retention="PT15S"):
    return ("<t:RecordingConfiguration><tt:Source><tt:SourceId>urn:onvif:dynamic:test</tt:SourceId>"
            f"<tt:Name>{escape(name)}</tt:Name><tt:Location/><tt:Description/>"
            "<tt:Address>rtsp://example.com/camera</tt:Address></tt:Source>"
            f"<tt:Content>Archive test</tt:Content><tt:MaximumRetentionTime>{retention}</tt:MaximumRetentionTime>"
            "</t:RecordingConfiguration>")


def record(soap, action, body="", **kwargs):
    return soap(action, body, service="recording", **kwargs)


def receiver(soap, action, body="", **kwargs):
    return soap(action, body, service="receiver", **kwargs)


def create(soap, name):
    return values(record(soap, "CreateRecording", configuration(name)), "RecordingToken")[0]


def check_capabilities(soap):
    caps, = record(soap, "GetServiceCapabilities")
    receiver_caps, = receiver(soap, "GetServiceCapabilities")
    assert receiver_caps.get("RTP_Multicast") == receiver_caps.get("RTP_TCP") == "false"
    assert receiver_caps.get("RTP_RTSP_TCP") == "true"
    assert caps.get("DynamicRecordings") == caps.get("DynamicTracks") == caps.get("Options") == "true"
    caps_legacy = soap("GetCapabilities", field("Category", "All"), service="device")
    rec = caps_legacy.find(f".//{{{TT}}}Recording")
    assert values(rec, "DynamicRecordings") == values(rec, "DynamicTracks") == values(rec, "ReceiverSource") == ["true"]
    for enabled in ("true", "1", "false", "0"):
        services = soap("GetServices", field("IncludeCapability", enabled), service="device")
        selected, = [item for item in services if values(item, "Namespace") == [SERVICE["recording"]]]
        remote, = [item for item in services if values(item, "Namespace") == [SERVICE["receiver"]]]
        nested = selected.find(f".//{{{SERVICE['recording']}}}Capabilities")
        remote_caps = remote.find(f".//{{{SERVICE['receiver']}}}Capabilities")
        if enabled in ("true", "1"):
            assert nested is not None and nested.attrib == caps.attrib
            assert remote_caps is not None and remote_caps.attrib == receiver_caps.attrib
        else:
            assert nested is None and remote_caps is None
    print("PASS direct and Device Recording capability workflows")


def check_recording(soap):
    token = create(soap, "Lifecycle")
    argument = field("RecordingToken", token)
    config = record(soap, "GetRecordingConfiguration", argument)
    assert values(config, "MaximumRetentionTime") == ["PT0S"]
    assert values(config, "Name") == ["Lifecycle"]
    item, = [row for row in record(soap, "GetRecordings") if values(row, "RecordingToken") == [token]]
    assert set(values(item, "TrackToken")) == {"VIDEO001", "AUDIO001", "META001"}
    assert len(record(soap, "SetRecordingConfiguration", argument + configuration("Updated", "PT10.25S"))) == 0
    record(soap, "SetRecordingConfiguration", argument + configuration("Updated", "PT0.0000001S"),
           fault="BadConfiguration", status=400)
    assert values(record(soap, "GetRecordingConfiguration", argument), "MaximumRetentionTime") == ["PT10.25S"]
    snapshot = find_recordings(soap, selectors(token))
    assert len(record(soap, "DeleteRecording", argument)) == 0
    record(soap, "GetRecordingConfiguration", argument, fault="NoRecording", status=400)
    soap("GetRecordingInformation", argument, fault="InvalidToken", status=400)
    state, items = recording_page(soap, snapshot)
    assert state == "Completed" and values(items[0], "RecordingToken") == [token]
    print("PASS recording lifecycle and immutable Search snapshot")


def track_config(kind, description):
    return ("<t:TrackConfiguration>"
            f"<tt:TrackType>{kind}</tt:TrackType><tt:Description>{escape(description)}</tt:Description>"
            "</t:TrackConfiguration>")


def check_tracks(soap):
    token = create(soap, "Tracks")
    recording = field("RecordingToken", token)
    video = field("TrackToken", "VIDEO001")
    assert len(record(soap, "SetTrackConfiguration", recording + video + track_config("Audio", "renamed"))) == 0
    current = record(soap, "GetTrackConfiguration", recording + video)
    assert values(current, "TrackType") == ["Video"] and values(current, "Description") == ["renamed"]
    record(soap, "CreateTrack", recording + track_config("Video", "duplicate"), fault="MaxTracks", status=500)
    assert len(record(soap, "DeleteTrack", recording + video)) == 0
    record(soap, "GetTrackConfiguration", recording + video, fault="NoTrack", status=400)
    options, = record(soap, "GetRecordingOptions", recording)
    assert options[1].get("SpareVideo") == options[1].get("SpareTotal") == "1"
    replacement = record(soap, "CreateTrack", recording + track_config("Video", "replacement"))
    assert values(replacement, "TrackToken")[0] != "VIDEO001"
    record(soap, "DeleteRecording", recording)
    print("PASS track lifecycle, immutable type, and spare capacity")


def job_config(recording, priority, mode, location):
    return (f"<t:JobConfiguration><tt:RecordingToken>{recording}</tt:RecordingToken>"
            f"<tt:Mode>{mode}</tt:Mode><tt:Priority>{priority}</tt:Priority><tt:Source>{location}</tt:Source>"
            "</t:JobConfiguration>")


def create_job(soap, recording, priority, mode, location):
    result = record(soap, "CreateRecordingJob", job_config(recording, priority, mode, location))
    assert values(result, "Priority") == [str(priority)] and not values(result, "AutoCreateReceiver")
    return values(result, "JobToken")[0], values(result, "Token")[0]


def source(kind, token, tracks=""):
    return f'<tt:SourceToken Type="{TT}/{kind}"><tt:Token>{token}</tt:Token></tt:SourceToken>{tracks}'


def job_state(soap, token):
    return job_details(soap, token).findtext(f"{{{TT}}}State")


def job_details(soap, token):
    details, = record(soap, "GetRecordingJobState", field("JobToken", token))
    return details


def track_states(details):
    return {track.findtext(f"{{{TT}}}Destination"): track.findtext(f"{{{TT}}}State")
            for track in details.findall(f"{{{TT}}}Sources/{{{TT}}}Tracks/{{{TT}}}Track")}


def wait_for(read, expected):
    end = time.monotonic() + 16
    while True:
        actual = read()
        if actual == expected:
            return
        assert time.monotonic() < end, (actual, expected)
        time.sleep(0.2)


def priority(soap, token, first, kind, source_token):
    recording = field("RecordingToken", token)
    assert record(soap, "GetRecordingOptions", recording)[0][0].get("Spare") == "1"
    wait_for(lambda: job_state(soap, first), "Active")
    second, _ = create_job(soap, token, 3, "Active", source(kind, source_token))
    assert job_state(soap, second) == "Active"
    assert job_state(soap, first) == "Idle"
    assert record(soap, "GetRecordingOptions", recording)[0][0].get("Spare") == "0"
    record(soap, "CreateRecordingJob", job_config(token, 4, "Active", source(kind, source_token)),
           fault="MaxRecordingJobs", status=500)
    assert values(record(soap, "GetRecordingJobConfiguration", field("JobToken", first)), "Mode") == ["Active"]
    record(soap, "DeleteRecordingJob", field("JobToken", second))
    wait_for(lambda: job_state(soap, first), "Active")
    assert record(soap, "GetRecordingOptions", recording)[0][0].get("Spare") == "1"


def check_profile_priority(soap):
    seed = record(soap, "GetRecordingJobs")
    for item in seed:
        assert len(record(soap, "DeleteRecordingJob", field("JobToken", values(item, "JobToken")[0]))) == 0
    token = create(soap, "Local priority")
    recording = field("RecordingToken", token)
    record(soap, "DeleteTrack", recording + field("TrackToken", "VIDEO001"))
    first, profile = create_job(soap, token, 1, "Active", source("Profile", "ProfileToken0"))
    priority(soap, token, first, "Profile", profile)
    job = field("JobToken", first)
    body = job_config(token, 2, "Active", source("Profile", profile))
    changed = record(soap, "SetRecordingJobConfiguration", job + body)
    assert values(changed, "Priority") == ["2"]
    record(soap, "SetRecordingJobConfiguration", job + job_config("another", 2, "Active", source("Profile", profile)),
           fault="BadConfiguration", status=400)
    now = datetime.now(timezone.utc).isoformat()
    time.sleep(1.2)
    assert set(values(coverage(soap, token, now), "TrackToken")) == {"AUDIO001", "META001"}
    end = datetime.now(timezone.utc).isoformat()
    history = page(soap, search(soap, now, end, scope=selectors(token), filters=topic(), initialize=True))
    assert {track for item in history for track in values(item, "TrackToken")} == {"AUDIO001", "META001"}
    uri = replay_uri(soap, token)
    connection = Rtsp(urlsplit(uri).hostname, urlsplit(uri).port)
    try:
        _, sdp = connection.request("DESCRIBE", uri, "Accept: application/sdp\r\n")
        assert b"m=video " not in sdp and b"a=x-onvif-track:AUDIO001" in sdp
        audio = next(section for section in sdp.split(b"\nm=") if section.startswith(b"audio "))
        control = re.search(rb"^a=control:(.+)\r?$", audio, re.M).group(1).decode().strip()
        track_url = control if "://" in control else f"{uri}/{control}"
        headers, _ = connection.request("SETUP", track_url, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n")
        session = re.search(r"^Session:\s*([^;\r\n]+)", headers, re.I | re.M).group(1)
        play = f"Session: {session}\r\nRequire: onvif-replay\r\nRange: clock={rtsp_clock(now)}-\r\n"
        connection.request("PLAY", uri, play)
        while True:
            channel, packet = connection.interleaved()
            if channel == 0:
                assert packet[0] >> 6 == 2
                break
        record(soap, "DeleteTrack", recording + field("TrackToken", "AUDIO001"))
        assert values(coverage(soap, token, now), "TrackToken") == ["META001"]
        connection.request("PLAY", uri, play, expected=404)
        record(soap, "DeleteRecordingJob", field("JobToken", first))
        record(soap, "DeleteRecording", recording)
        connection.request("DESCRIBE", uri, "Accept: application/sdp\r\n", expected=404)
    finally:
        connection.socket.close()
    print("PASS local Profile priority sequence and replay without video")


def receiver_config(uri, protocol, mode="AutoConnect"):
    return ("<t:Configuration>"
            f"<tt:Mode>{mode}</tt:Mode><tt:MediaUri>{escape(uri)}</tt:MediaUri>"
            "<tt:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport>"
            f"<tt:Protocol>{protocol}</tt:Protocol></tt:Transport></tt:StreamSetup></t:Configuration>")


def video_coverage(soap, token, when):
    return next((track for track in coverage(soap, token, when.isoformat()).iter(f"{{{TT}}}TrackAttributes")
                 if values(track, "TrackToken") == ["VIDEO001"]), None)


def wait_for_video(soap, token, when):
    wait_for(lambda: video_coverage(soap, token, when) is not None, True)


def check_default_receiver_priority(soap, advertised_port):
    token = create(soap, "Default Receiver priority")
    first, remote = create_job(soap, token, 1, "Idle", "<tt:AutoCreateReceiver>true</tt:AutoCreateReceiver>")
    config = receiver(soap, "GetReceiver", field("ReceiverToken", remote))
    assert values(config, "Mode") == ["AutoConnect"]
    assert values(config, "MediaUri") == ["rtsp://127.0.0.1:8554/Live&HighStream"]
    assert values(config, "Stream") == ["RTP-Unicast"] and values(config, "Protocol") == ["RTSP"]
    assert urlsplit(replay_uri(soap, token)).port == advertised_port
    job_mode(soap, first, "Active")
    wait_for(lambda: job_state(soap, first) in ("Active", "PartiallyActive"), True)
    wait_for_video(soap, token, datetime.now(timezone.utc))

    second, _ = create_job(soap, token, 3, "Active", source("Receiver", remote))
    wait_for(lambda: job_state(soap, second) in ("Active", "PartiallyActive"), True)
    assert track_states(job_details(soap, second))["VIDEO001"] == "Active"
    assert track_states(job_details(soap, first))["VIDEO001"] == "Idle"
    wait_for_video(soap, token, datetime.now(timezone.utc))
    record(soap, "DeleteRecordingJob", field("JobToken", second))
    wait_for(lambda: track_states(job_details(soap, first)).get("VIDEO001"), "Active")
    wait_for_video(soap, token, datetime.now(timezone.utc))
    record(soap, "DeleteRecording", field("RecordingToken", token))
    print(f"PASS 3-1-12 default Receiver ingests, preempts and resumes with advertised RTSP port {advertised_port}")


def check_receiver_priority(soap, protocol):
    token = create(soap, f"Receiver {protocol}")
    first, remote = create_job(soap, token, 1, "Idle", "<tt:AutoCreateReceiver>true</tt:AutoCreateReceiver>")
    argument = field("ReceiverToken", remote)
    assert values(receiver(soap, "GetReceiverState", argument), "AutoCreated") == ["true"]
    assert remote in values(receiver(soap, "GetReceivers"), "Token")
    uri = f"{'http' if protocol == 'HTTP' else 'rtsp'}://127.0.0.1:{8080 if protocol == 'HTTP' else 8554}/Live&HighStream"
    receiver(soap, "ConfigureReceiver", argument + receiver_config(uri, protocol))
    job_mode(soap, first, "Active")
    priority(soap, token, first, "Receiver", remote)
    selected = f'<tt:IncludedSources Type="{TT}/Receiver"><tt:Token>{remote}</tt:Token></tt:IncludedSources>'
    search_state, matched = recording_page(soap, find_recordings(soap, selected))
    assert search_state == "Completed" and len(matched) == 1 and values(matched[0], "RecordingToken") == [token]
    assert values(receiver(soap, "GetReceiverState", argument), "State") == ["Connected"]
    receiver(soap, "SetReceiverMode", argument + field("Mode", "NeverConnect"))
    wait_for(lambda: job_state(soap, first), "Error")
    receiver(soap, "SetReceiverMode", argument + field("Mode", "AutoConnect"))
    wait_for(lambda: job_state(soap, first), "Active")
    record(soap, "DeleteRecordingJob", field("JobToken", first))
    receiver(soap, "GetReceiver", argument, fault="UnknownToken", status=400)
    record(soap, "DeleteRecording", field("RecordingToken", token))
    find_recordings(soap, selected, fault="InvalidSource")
    print(f"PASS Receiver priority, reconfiguration, reconnect and cleanup via {protocol}")


def check_receiver_lifecycle(soap):
    def profile_uri(profile):
        response = soap("GetStreamUri", field("Protocol", "RTSP") + field("ProfileToken", profile), service="media2")
        uri, = values(response, "Uri")
        assert urlsplit(uri).hostname == "127.0.0.1"
        return uri

    def current_video():
        wait_for(lambda: job_state(soap, job), "Active")
        when = datetime.now(timezone.utc)
        wait_for_video(soap, token, when)
        return when

    def attributes(when):
        track = video_coverage(soap, token, when)
        assert track is not None, when
        return tuple(values(track, name)[0] for name in ("Width", "Height", "Encoding"))

    def assert_stopped(previous, expected):
        when = datetime.now(timezone.utc)
        before = attributes(previous)
        time.sleep(2.1)  # Allow an erroneous open interval to publish coverage at this timestamp.
        assert video_coverage(soap, token, when) is None
        assert attributes(previous) == before == expected

    initial_uri, replacement_uri = (profile_uri(profile) for profile in ("ProfileToken0", "ProfileToken1"))
    assert initial_uri != replacement_uri
    initial_attributes, replacement_attributes = ("1280", "720", "JPEG"), ("640", "480", "JPEG")
    token = create(soap, "Receiver lifecycle")
    created = receiver(soap, "CreateReceiver", receiver_config(initial_uri, "RTSP"))
    remote, = values(created, "Token")
    argument = field("ReceiverToken", remote)

    def connection_state():
        state, = values(receiver(soap, "GetReceiverState", argument), "State")
        return state

    job, _ = create_job(soap, token, 1, "Idle", source("Receiver", remote, VIDEO_MAPPING))
    job_argument = field("JobToken", job)
    assert job_state(soap, job) == "Idle" and connection_state() == "NotConnected"
    job_mode(soap, job, "Active")
    initial = current_video()
    assert attributes(initial) == initial_attributes and connection_state() == "Connected"
    print("PASS 2-1-20 Receiver-backed recording starts after media arrives")

    job_mode(soap, job, "Idle")
    wait_for(connection_state, "NotConnected")
    assert job_state(soap, job) == "Idle"
    assert_stopped(initial, initial_attributes)
    print("PASS 2-1-22 Idle stops footage and releases AutoConnect demand")

    job_mode(soap, job, "Active")
    before_disable = current_video()
    receiver(soap, "SetReceiverMode", argument + field("Mode", "NeverConnect"))
    wait_for(connection_state, "NotConnected")
    wait_for(lambda: job_state(soap, job), "Error")
    assert "Active" not in track_states(job_details(soap, job)).values()
    assert_stopped(before_disable, initial_attributes)
    print("PASS 2-1-23 NeverConnect stops Receiver-backed footage")

    receiver(soap, "SetReceiverMode", argument + field("Mode", "AutoConnect"))
    before_switch = current_video()
    receiver(soap, "ConfigureReceiver", argument + receiver_config(replacement_uri, "RTSP", "AlwaysConnect"))
    after_switch = current_video()
    assert attributes(before_switch) == initial_attributes
    assert attributes(after_switch) == replacement_attributes
    later = current_video()
    assert attributes(later) == replacement_attributes and connection_state() == "Connected"
    print("PASS 2-1-27 Receiver reconfiguration changes new footage and preserves earlier attributes")

    record(soap, "DeleteRecordingJob", job_argument)
    record(soap, "GetRecordingJobState", job_argument, fault="NoRecordingJob", status=400)
    assert_stopped(later, replacement_attributes)
    assert connection_state() == "Connected"
    assert values(receiver(soap, "GetReceiver", argument), "MediaUri") == [replacement_uri]
    receiver(soap, "DeleteReceiver", argument)
    record(soap, "DeleteRecording", field("RecordingToken", token))
    print("PASS 2-1-25 deleting a job stops footage and preserves the manual AlwaysConnect Receiver")


@contextmanager
def rtsp_source(binary, config, log):
    with log.open("w+") as output:
        process = subprocess.Popen([str(binary.resolve()), str(config)], stdout=output, stderr=subprocess.STDOUT)
        try:
            def listening():
                assert process.poll() is None, log.read_text()
                try:
                    with socket.create_connection(("127.0.0.1", 8555), timeout=0.25):
                        return True
                except OSError:
                    return False
            wait_for(listening, True)
            yield
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)


def check_receiver_loss(soap, binary, config, directory):
    producer = directory / "producer"
    shutil.copytree(config, producer, ignore=shutil.ignore_patterns("recording_archive.json"))
    common = producer / "common.config"
    settings = json.loads(common.read_text())
    settings["addresses"].update(http_port="8081", rtsp_port="8555")
    settings["https"]["enabled"] = False
    settings["recording"]["initialize_archive"] = False
    common.write_text(json.dumps(settings))
    discovery = producer / "discovery.config"
    configuration = json.loads(discovery.read_text())
    configuration["enabled"] = False
    discovery.write_text(json.dumps(configuration))

    recording = create(soap, "Receiver loss")
    first, remote = create_job(soap, recording, 1, "Idle", "<tt:AutoCreateReceiver>true</tt:AutoCreateReceiver>")
    argument = field("ReceiverToken", remote)
    receiver(soap, "ConfigureReceiver", argument + receiver_config("rtsp://127.0.0.1:8555/Live&HighStream", "RTSP"))
    with rtsp_source(binary, producer, directory / "producer.log"):
        job_mode(soap, first, "Active")
        wait_for(lambda: job_state(soap, first), "Active")
    wait_for(lambda: job_state(soap, first), "Error")
    with rtsp_source(binary, producer, directory / "producer-restart.log"):
        wait_for(lambda: job_state(soap, first), "Active")
        record(soap, "DeleteRecording", field("RecordingToken", recording))
    receiver(soap, "GetReceiver", argument, fault="UnknownToken", status=400)
    print("PASS Receiver detects source shutdown, reconnects, and cleans up after cascading deletion")


@contextmanager
def subscribed(endpoint, *topics):
    expression = " | ".join(f"topic:RecordingConfig/{name}" for name in topics)
    body = topic_filter(expression, CONCRETE_SET) if len(topics) > 1 else topic_filter(expression)
    response = event_call(endpoint, "CreatePullPointSubscription", body, parse=etree.fromstring)
    address = response.findtext(f".//{{{A}}}Address")
    try:
        yield address
    finally:
        event_call(address, "Unsubscribe")


def source_items(node):
    items = node.findall(f"{{{T}}}Source/{{{T}}}SimpleItem")
    result = {item.get("Name"): item.get("Value") for item in items}
    assert len(result) == len(items)
    return result


def event_message(notification, name):
    topic_node, = notification.findall(f"{{{W}}}Topic")
    assert topic_node.text == f"tns1:RecordingConfig/{name}", topic_node.text
    message, = notification.findall(f"{{{W}}}Message/{{{T}}}Message")
    return message


def event_messages(soap, address, limit=1, timeout="PT1S"):
    envelope = event_call(address, "PullMessages",
                          f"<e:Timeout>{timeout}</e:Timeout><e:MessageLimit>{limit}</e:MessageLimit>",
                          parse=etree.fromstring)
    response, = envelope.find(f"{{{S}}}Body")
    soap.service["event"].validate(etree.tostring(response))
    current, termination = (response.findtext(f"{{{E}}}{name}") for name in ("CurrentTime", "TerminationTime"))
    assert current.endswith("Z") and termination.endswith("Z"), (current, termination)
    lease = (datetime.fromisoformat(termination) - datetime.fromisoformat(current)).total_seconds()
    assert 59 <= lease <= 60, lease
    messages = response.findall(f"{{{W}}}NotificationMessage")
    assert len(messages) <= limit
    return messages


def config_payload(soap, notification, name, tokens, committed):
    message = event_message(notification, name)
    assert message.get("PropertyOperation") is None
    assert source_items(message) == tokens
    data, = message.findall(f"{{{T}}}Data")
    item, = list(data)
    assert item.tag == f"{{{T}}}ElementItem" and item.attrib == {"Name": "Configuration"}
    payload, = list(item)
    type_name = f"{{{T}}}{name}"
    assert payload.tag == type_name
    # ElementItem's lax wildcard cannot enforce this local element's named type.
    soap.service["recording"].maps.types[type_name].validate(payload)

    def contents(element):
        return element.attrib, element.text or "", [(child.tag, contents(child)) for child in element]

    assert contents(payload) == contents(committed), (etree.tostring(payload), etree.tostring(committed))


def check_config_events(soap, endpoint):
    with subscribed(endpoint, "RecordingConfiguration", "TrackConfiguration") as address:
        token = create(soap, "Configuration events")
        recording = field("RecordingToken", token)
        track = recording + field("TrackToken", "VIDEO001")
        record(soap, "SetRecordingConfiguration", recording + configuration("Updated events", "PT10.25S"))
        record(soap, "SetTrackConfiguration", track + track_config("Audio", "renamed"))
        for name, argument, tokens in (
                ("RecordingConfiguration", recording, {"RecordingToken": token}),
                ("TrackConfiguration", track, {"RecordingToken": token, "TrackToken": "VIDEO001"})):
            committed, = record(soap, f"Get{name}", argument)
            notification, = event_messages(soap, address)
            config_payload(soap, notification, name, tokens, committed)
        assert not event_messages(soap, address)
        record(soap, "DeleteRecording", recording)
    print("PASS filtered recording and track configuration payloads and pinned types")


def check_lifecycle_events(soap, endpoint):
    names = {"CreateRecording", "CreateTrack", "DeleteRecording", "DeleteTrack"}

    def expect(address, token, *events):
        actual = []
        for _ in events:
            notification, = event_messages(soap, address)
            name = notification.findtext(f"{{{W}}}Topic").rsplit("/", 1)[-1]
            assert name in names
            message = event_message(notification, name)
            assert message.get("PropertyOperation") is None
            tokens = source_items(message)
            assert tokens.pop("RecordingToken") == token
            assert set(tokens) == ({"TrackToken"} if name.endswith("Track") else set())
            actual.append((name, tokens.get("TrackToken", "")))
        assert sorted(actual) == sorted(events)
        assert not event_messages(soap, address), "Duplicate lifecycle event"

    with subscribed(endpoint, *sorted(names)) as lifecycle, subscribed(endpoint, "DeleteTrackData") as data:
        token = create(soap, "Lifecycle events")
        recording = field("RecordingToken", token)
        expect(lifecycle, token, ("CreateRecording", ""), ("CreateTrack", "VIDEO001"),
               ("CreateTrack", "AUDIO001"), ("CreateTrack", "META001"))
        first, _ = create_job(soap, token, 1, "Active", source("Profile", "ProfileToken0", VIDEO_MAPPING))
        wait_for(lambda: job_state(soap, first), "Active")
        captured = datetime.now(timezone.utc).isoformat()
        wait_for(lambda: "VIDEO001" in values(coverage(soap, token, captured), "TrackToken"), True)
        job_mode(soap, first, "Idle")
        info, = soap("GetRecordingInformation", recording)
        video, = [track for track in info.findall(f"{{{T}}}Track") if values(track, "TrackToken") == ["VIDEO001"]]
        expected_times = {"StartTime": values(video, "DataFrom")[0], "EndTime": values(video, "DataTo")[0]}
        record(soap, "DeleteRecordingJob", field("JobToken", first))
        record(soap, "DeleteTrack", recording + field("TrackToken", "VIDEO001"))
        expect(lifecycle, token, ("DeleteTrack", "VIDEO001"))
        notification, = event_messages(soap, data)
        message = event_message(notification, "DeleteTrackData")
        assert message.get("PropertyOperation") is None
        assert source_items(message) == {"RecordingToken": token, "TrackToken": "VIDEO001"}
        items = message.findall(f"{{{T}}}Data/{{{T}}}SimpleItem")
        assert len(items) == 2 and {item.get("Name"): item.get("Value") for item in items} == expected_times
        assert not event_messages(soap, data)

        created = record(soap, "CreateTrack", recording + track_config("Video", "Replacement"))
        replacement, = values(created, "TrackToken")
        expect(lifecycle, token, ("CreateTrack", replacement))
        record(soap, "DeleteRecording", recording)
        expect(lifecycle, token, ("DeleteRecording", ""), ("DeleteTrack", replacement),
               ("DeleteTrack", "AUDIO001"), ("DeleteTrack", "META001"))
        assert not event_messages(soap, data), "Track-data deletion requires recorded coverage"
    print("PASS direct and implicit recording/track lifecycle and track-data deletion with MessageLimit=1")


def check_event_descriptions(properties):
    corrections = {
        "RecordingConfiguration": {"RecordingToken": "tt:RecordingReference"},
        "TrackConfiguration": {"RecordingToken": "tt:RecordingReference", "TrackToken": "tt:TrackReference"},
        "RecordingJobConfiguration": {"RecordingJobToken": "tt:RecordingJobReference"},
        "DeleteTrackData": {"RecordingToken": "tt:RecordingReference", "TrackToken": "tt:TrackReference"},
    }
    recordings, = properties.findall(f".//{{{TOPICS}}}RecordingConfig")
    for name, tokens in corrections.items():
        description, = recordings.findall(f"{name}/{{{T}}}MessageDescription")
        assert description.get("IsProperty") == "false"
        fields = description.findall(f"{{{T}}}Source/{{{T}}}SimpleItemDescription")
        assert len(fields) == len(tokens)
        assert {field.get("Name"): field.get("Type") for field in fields} == tokens
        data, = description.findall(f"{{{T}}}Data")
        if name == "DeleteTrackData":
            assert len(data) == 2
            assert [(item.tag, dict(item.attrib)) for item in data] == [
                (f"{{{T}}}SimpleItemDescription", {"Name": name, "Type": "xsd:dateTime"})
                for name in ("StartTime", "EndTime")]
        else:
            item, = list(data)
            assert item.tag == f"{{{T}}}ElementItemDescription"
            assert item.attrib == {"Name": "Configuration", "Type": f"tt:{name}"}


def job_state_payload(soap, message):
    node, = message.findall(f".//{{{T}}}Message")
    data, = node.findall(f"{{{T}}}Data")
    item, = data.findall(f"{{{T}}}ElementItem")
    assert item.get("Name") == "Information"
    payload, = list(item)
    type_name = f"{{{TT}}}RecordingJobStateInformation"
    assert payload.tag == type_name
    soap.service["recording"].maps.types[type_name].validate(payload)
    return node, payload


def check_pull_timeout_contract(soap, subscription):
    limit = "<e:MessageLimit>1</e:MessageLimit>"
    oversized_timeout = "<e:Timeout>PT60.00000000001S</e:Timeout>"
    for timeout in ("", "<e:Timeout></e:Timeout>", "<Timeout>PT1S</Timeout>",
                    "<e:Timeout>PT1S</e:Timeout><e:Timeout>PT2S</e:Timeout>",
                    "<e:Timeout>PT<e:Part/>1S</e:Timeout>", "<e:Timeout>-PT1S</e:Timeout>",
                    "<e:Timeout>P1M</e:Timeout>", "<e:Timeout>malformed</e:Timeout>",
                    oversized_timeout):
        event_call(subscription, "SetSynchronizationPoint")
        envelope = event_call(subscription, "PullMessages", timeout + limit, expected=400, parse=etree.fromstring)
        soap.fault.assertValid(envelope)
        fault, = envelope.find(f"{{{S}}}Body")
        assert fault.findtext(f"{{{S}}}Code/{{{S}}}Value") == "s:Sender"
        detail = fault.find(f"{{{S}}}Detail")
        if timeout == oversized_timeout:
            typed, = detail
            assert typed.tag == f"{{{E}}}PullMessagesFaultResponse"
            soap.service["event"].validate(etree.tostring(typed))
            assert [(node.tag, node.text) for node in typed] == [
                (f"{{{E}}}MaxTimeout", "PT60S"), (f"{{{E}}}MaxMessageLimit", "256")]
            assert envelope.findtext(f"{{{S}}}Header/{{{A}}}Action") == (
                f"{E}/PullPointSubscription/PullMessages/Fault/PullMessagesFaultResponse")
        else:
            assert detail is None
        start = time.monotonic()
        assert event_messages(soap, subscription, limit=1024, timeout="PT1M" if detail is not None else "PT0S")
        assert time.monotonic() - start < 2, "Queued notifications should return immediately"
    print("PASS invalid and over-limit PullMessages faults preserve queued events and allow oversized batches")


def check_a62_job_state_polls(soap, endpoint):
    recording = create(soap, "A.62 JobState polling")
    profile = "ProfileToken0"
    audio = "<tt:Tracks><tt:SourceTag>Audio</tt:SourceTag><tt:Destination>AUDIO001</tt:Destination></tt:Tracks>"
    job, _ = create_job(soap, recording, 1, "Idle", source("Profile", profile, VIDEO_MAPPING + audio))
    competitor, _ = create_job(soap, recording, 2, "Idle", source("Profile", profile, VIDEO_MAPPING))
    with subscribed(endpoint, "JobState") as subscription:
        check_pull_timeout_contract(soap, subscription)
        for action_job, mode, state, expected_tracks in (
                (job, "Active", "Active", {"VIDEO001": "Active", "AUDIO001": "Active"}),
                (competitor, "Active", "PartiallyActive", {"VIDEO001": "Idle", "AUDIO001": "Active"}),
                (job, "Idle", "Idle", {"VIDEO001": "Idle", "AUDIO001": "Idle"})):
            event_call(subscription, "SetSynchronizationPoint")
            start = datetime.now(timezone.utc)
            job_mode(soap, action_job, mode)
            end = datetime.now(timezone.utc)
            older = 0
            for _ in range(10):
                message, = event_messages(soap, subscription, timeout="PT20S")
                node = event_message(message, "JobState")
                stamp = node.get("UtcTime")
                assert stamp.endswith("Z"), stamp
                stamp = datetime.fromisoformat(stamp)
                if stamp < start:
                    older += 1
                if source_items(node) != {"RecordingJobToken": job} or node.get("PropertyOperation") != "Changed":
                    continue
                state_item, = node.findall(f"{{{T}}}Data/{{{T}}}SimpleItem")
                assert state_item.attrib == {"Name": "State", "Value": state}
                assert older and start <= stamp <= end, (older, stamp, start, end)
                _, payload = job_state_payload(soap, message)
                assert payload.findtext(f"{{{TT}}}RecordingToken") == recording
                assert payload.findtext(f"{{{TT}}}State") == state
                origin, = payload.findall(f"{{{TT}}}Sources")
                reference, = origin.findall(f"{{{TT}}}SourceToken")
                assert reference.get("Type") == f"{TT}/Profile" and reference.findtext(f"{{{TT}}}Token") == profile
                assert origin.findtext(f"{{{TT}}}State") == state
                assert track_states(payload) == expected_tracks
                break
            else:
                raise AssertionError(f"Missing JobState transition to {state}")
        event_messages(soap, subscription, limit=256, timeout="PT0S")
        start = time.monotonic()
        assert not event_messages(soap, subscription, timeout="PT0.5S")
        elapsed = time.monotonic() - start
        assert 0.49 <= elapsed < 1.5, elapsed
        start = time.monotonic()
        assert not event_messages(soap, subscription, timeout="PT20S")
        elapsed = time.monotonic() - start
        assert 19.9 <= elapsed < 21.5, elapsed
    record(soap, "DeleteRecording", field("RecordingToken", recording))
    print(f"PASS A.62 single-message polls deliver Active, PartiallyActive and Idle; empty PT20S took {elapsed:.2f}s")


def check_events(soap, subscription):
    token = create(soap, "Events")
    recording = field("RecordingToken", token)
    malformed = field("TrackToken", "missing")
    record(soap, "DeleteTrack", recording + malformed, fault="NoTrack", status=400)
    record(soap, "DeleteTrack", recording + field("TrackToken", "VIDEO001"))
    record(soap, "SetRecordingConfiguration", recording + configuration("Updated events", "PT0S"))
    first, _ = create_job(soap, token, 1, "Active", source("Profile", "ProfileToken0"))
    event_call(subscription, "SetSynchronizationPoint")
    item, = receiver(soap, "CreateReceiver", receiver_config(
        "rtsp://user:example-password@127.0.0.1:1/unreachable?example-secret=1", "RTSP", "AlwaysConnect"))
    remote = values(item, "Token")[0]
    messages = []
    end = time.monotonic() + 12
    while time.monotonic() < end:
        messages.extend(pull(subscription))
        if any(m.findtext(f"{{{W}}}Topic") == "tns1:Receiver/ConnectionFailed" for m in messages):
            break
    def matching(topic, name, value):
        return [message for message in messages if message.findtext(f"{{{W}}}Topic") == topic and
                any(item.get("Name") == name and item.get("Value") == value
                    for item in message.findall(f".//{{{T}}}SimpleItem"))]
    assert matching("tns1:RecordingConfig/CreateRecording", "RecordingToken", token)
    assert matching("tns1:RecordingConfig/DeleteTrack", "TrackToken", "VIDEO001")
    configs = matching("tns1:RecordingConfig/RecordingConfiguration", "RecordingToken", token)
    assert any(node.find(f".//{{{T}}}ElementItem").get("Name") == "Configuration" for node in configs)
    assert not matching("tns1:RecordingConfig/DeleteTrack", "TrackToken", "missing")
    states = matching("tns1:RecordingConfig/JobState", "RecordingJobToken", first)
    assert any(node.find(f".//{{{T}}}Message").get("PropertyOperation") == "Initialized" for node in states)
    for state in states:
        job_state_payload(soap, state)
    assert matching("tns1:Receiver/ChangeState", "ReceiverToken", remote)
    failures = matching("tns1:Receiver/ConnectionFailed", "ReceiverToken", remote)
    assert failures
    for message in failures:
        for value in message.findall(f".//{{{T}}}SimpleItem"):
            assert "example-password" not in value.get("Value") and "example-secret" not in value.get("Value")
    argument = field("ReceiverToken", remote)
    zone = 2**31 - 1
    assert zone not in {index for index, _ in socket.if_nameindex()}
    unresolved = f"rtsp://fe80::1%{zone}:8555/source"
    normalized = f"rtsp://[fe80::1%25{zone}]:8555/source"
    receiver(soap, "ConfigureReceiver", argument + receiver_config(unresolved, "RTSP", "AlwaysConnect"))
    assert values(receiver(soap, "GetReceiver", argument), "MediaUri") == [normalized]

    def scoped_failure():
        messages.extend(pull(subscription))
        return any(item.get("Name") == "MediaUri" and item.get("Value") == normalized
                   for message in matching("tns1:Receiver/ConnectionFailed", "ReceiverToken", remote)
                   for item in message.findall(f".//{{{T}}}SimpleItem"))

    wait_for(scoped_failure, True)
    wait_for(lambda: values(receiver(soap, "GetReceiverState", argument), "State"), ["NotConnected"])
    receiver(soap, "DeleteReceiver", argument)
    record(soap, "DeleteRecording", recording)
    print("PASS PullPoint lifecycle, synchronization, failed mutation, credential-safe Receiver events and unresolved scope")


def failed_job_update(soap, body):
    namespace = SERVICE["recording"]
    operation = "SetRecordingJobConfiguration"
    payload = (f'<s:Envelope xmlns:s="{S}" xmlns:t="{namespace}" xmlns:tt="{T}">'
               f'<s:Body><t:{operation}>{body}</t:{operation}></s:Body></s:Envelope>').encode()
    soap.service["recording"].validate(etree.tostring(etree.fromstring(payload).find(f"{{{S}}}Body")[0]))
    status, _, response = request("http", 8080, "/onvif/recording_service", payload,
                                  {"Content-Type": f'application/soap+xml; action="{namespace}/{operation}"'})
    assert status == 500, (status, response)
    envelope = etree.fromstring(response)
    soap.fault.assertValid(envelope)
    assert envelope.findtext(f".//{{{S}}}Fault/{{{S}}}Code/{{{S}}}Value") == "s:Receiver"


def check_filtered_job_events(soap, endpoint, archive):
    token = create(soap, "Filtered job states")
    profile = "ProfileToken0"
    first, _ = create_job(soap, token, 1, "Idle", source("Profile", profile, VIDEO_MAPPING))
    control, _ = create_job(soap, token, 0, "Idle", source("Profile", profile, VIDEO_MAPPING))
    def received(subscription):
        results = []
        for message in event_messages(soap, subscription):
            assert event_message(message, "JobState") is not None
            node, payload = job_state_payload(soap, message)
            job_item, = node.findall(f"{{{T}}}Source/{{{T}}}SimpleItem")
            state_item, = node.findall(f"{{{T}}}Data/{{{T}}}SimpleItem")
            assert job_item.get("Name") == "RecordingJobToken" and state_item.get("Name") == "State"
            job = job_item.get("Value")
            state = state_item.get("Value")
            assert payload.findtext(f"{{{T}}}RecordingToken") == token
            assert payload.findtext(f"{{{T}}}State") == state
            origin, = payload.findall(f"{{{T}}}Sources")
            reference, = origin.findall(f"{{{T}}}SourceToken")
            assert reference.get("Type") == f"{TT}/Profile" and reference.findtext(f"{{{T}}}Token") == profile
            assert origin.findtext(f"{{{T}}}State") == state
            track, = origin.findall(f"{{{T}}}Tracks/{{{T}}}Track")
            assert [track.findtext(f"{{{T}}}{field}") for field in ("SourceTag", "Destination", "State")] == [
                "Video", "VIDEO001", state]
            assert track.find(f"{{{T}}}Error") is None
            results.append((job, node.get("PropertyOperation"), state))
        return results

    def expect(subscription, *entries):
        seen = []
        end = time.monotonic() + 8
        while not all(entry in seen for entry in entries) and time.monotonic() < end:
            seen.extend(received(subscription))
        assert sorted(seen) == sorted(entries), (seen, entries)

    with subscribed(endpoint, "JobState") as subscription:
        snapshot = ((first, "Initialized", "Idle"), (control, "Initialized", "Idle"))
        expect(subscription, *snapshot)
        event_call(subscription, "SetSynchronizationPoint")
        expect(subscription, *snapshot)
        print("PASS 2-1-28 filtered JobState initialization and synchronization")

        job_mode(soap, first, "Active")
        expect(subscription, (first, "Changed", "Active"))
        with subscribed(endpoint, "RecordingJobConfiguration") as configs:
            job = field("JobToken", first)
            location = source("Profile", profile, VIDEO_MAPPING)
            update = job + job_config(token, 1, "Idle", location)
            committed, = record(soap, "SetRecordingJobConfiguration", update)
            assert values(committed, "Mode") == ["Idle"]
            expect(subscription, (first, "Changed", "Idle"))
            notification, = event_messages(soap, configs)
            config_payload(soap, notification, "RecordingJobConfiguration", {"RecordingJobToken": first}, committed)

            record(soap, "SetRecordingJobConfiguration", update)
            record(soap, "SetRecordingJobConfiguration", job + job_config("missing", 1, "Active", location),
                   fault="BadConfiguration", status=400)

            # A directory at the JSON path prevents atomic replacement even when the server runs as root.
            saved = archive.with_suffix(".backup")
            archive.rename(saved)
            try:
                archive.mkdir()
                failed_job_update(soap, job + job_config(token, 1, "Active", location))
            finally:
                if archive.is_dir():
                    archive.rmdir()
                saved.rename(archive)
            assert job_state(soap, first) == "Idle"
            assert values(record(soap, "GetRecordingJobConfiguration", job), "Mode") == ["Idle"]
            assert not event_messages(soap, configs)
            assert received(subscription) == []
        print("PASS independent JobState and job configuration events, idempotent retry and failed commits")

        job_mode(soap, first, "Active")
        expect(subscription, (first, "Changed", "Active"))
        record(soap, "DeleteRecordingJob", field("JobToken", first))
        expect(subscription, (first, "Deleted", "Active"))
        event_call(subscription, "SetSynchronizationPoint")
        expect(subscription, (control, "Initialized", "Idle"))
        assert received(subscription) == []
        print("PASS 2-1-30 JobState deletion carries the last state and disappears from synchronization")
    record(soap, "DeleteRecording", field("RecordingToken", token))


@contextmanager
def link_local_rtsp_source(interface):
    import gi

    gi.require_version("Gst", "1.0")
    gi.require_version("GstRtspServer", "1.0")
    from gi.repository import GLib, Gst, GstRtspServer

    index = socket.if_nametoindex(interface)
    addresses = []
    for line in Path("/proc/net/if_inet6").read_text().splitlines():
        address, device_index, _, scope, flags, _ = line.split()
        if int(device_index, 16) == index and int(scope, 16) == 0x20 and not int(flags, 16) & 0x48:
            addresses.append(ipaddress.IPv6Address(int(address, 16)))
    assert addresses, f"No usable link-local IPv6 address on {interface}"
    address = str(addresses[0])

    Gst.init(None)
    server = GstRtspServer.RTSPServer(address="::", service="0")
    factory = GstRtspServer.RTSPMediaFactory()
    factory.set_launch("( videotestsrc is-live=true ! video/x-raw,format=I420,width=320,height=240,framerate=15/1 "
                       "! jpegenc ! rtpjpegpay name=pay0 pt=96 )")
    server.get_mount_points().add_factory("/source", factory)
    listener = server.attach(None)
    assert listener, "Could not bind the IPv6 RTSP producer"
    loop = GLib.MainLoop()
    worker = threading.Thread(target=loop.run, daemon=True)
    worker.start()
    try:
        port = server.get_bound_port()
        with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as connection:
            connection.settimeout(2)
            connection.connect((address, port, 0, index))
        yield f"rtsp://{address}%{index}:{port}/source", f"rtsp://[{address}%25{index}]:{port}/source"
    finally:
        GLib.source_remove(listener)
        loop.quit()
        worker.join(timeout=5)


def check_link_local_receiver(soap, endpoint, interface):
    with link_local_rtsp_source(interface) as (uri, normalized):
        token = create(soap, "Link-local IPv6 Receiver")
        job, remote = create_job(soap, token, 1, "Idle", "<tt:AutoCreateReceiver>true</tt:AutoCreateReceiver>")
        argument = field("ReceiverToken", remote)
        response = event_call(endpoint, "CreatePullPointSubscription")
        subscription = response.findtext(f".//{{{A}}}Address")

        def active_job_event():
            for message in pull(subscription):
                if message.findtext(f"{{{W}}}Topic") != "tns1:RecordingConfig/JobState":
                    continue
                node, payload = job_state_payload(soap, message)
                items = {item.get("Name"): item.get("Value") for item in node.findall(f".//{{{T}}}SimpleItem")}
                if items.get("RecordingJobToken") != job or items.get("State") not in ("Active", "PartiallyActive"):
                    continue
                assert node.get("PropertyOperation") == "Changed"
                assert payload.findtext(f"{{{T}}}State") == items["State"]
                assert payload.findtext(f"{{{T}}}RecordingToken") == token
                assert payload.findtext(f"{{{T}}}Sources/{{{T}}}SourceToken/{{{T}}}Token") == remote
                assert track_states(payload)["VIDEO001"] == "Active"
                return True
            return False

        try:
            receiver(soap, "ConfigureReceiver", argument + receiver_config(uri, "RTSP", "AlwaysConnect"))
            assert values(receiver(soap, "GetReceiver", argument), "MediaUri") == [normalized]
            job_mode(soap, job, "Active")
            wait_for(lambda: job_state(soap, job) in ("Active", "PartiallyActive"), True)
            assert values(receiver(soap, "GetReceiverState", argument), "State") == ["Connected"]
            when = datetime.now(timezone.utc)
            wait_for_video(soap, token, when)
            track = video_coverage(soap, token, when)
            assert [values(track, name) for name in ("Width", "Height", "Encoding")] == [["320"], ["240"], ["JPEG"]]
            wait_for(active_job_event, True)
        finally:
            event_call(subscription, "Unsubscribe")
            record(soap, "DeleteRecording", field("RecordingToken", token))
    print(f"PASS 2-1-20 link-local IPv6 ingest, searchable footage and JobState notification on {interface}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--contract", type=Path, required=True)
    parser.add_argument("--ipv6-interface", help="Run the link-local scenario on this Linux interface")
    args = parser.parse_args()
    soap = Soap(args.contract)
    with tempfile.TemporaryDirectory(prefix="osrv-dynamic-recording-") as directory:
        path = Path(directory)
        config = path / "config"
        shutil.copytree(ROOT / "server_configs", config, ignore=shutil.ignore_patterns("recording_archive.json"))
        common = config / "common.config"
        settings = json.loads(common.read_text())
        settings["authentication"] = "none"
        common.write_text(json.dumps(settings))
        event_config = config / "event.config"
        event_settings = json.loads(event_config.read_text())
        event_settings["PullPoint"].update(Timeout="22", IgnoreClientsTimeout=True)
        event_config.write_text(json.dumps(event_settings))
        with running(args.binary, config, path / "server.log"):
            check_capabilities(soap)
            check_recording(soap)
            check_tracks(soap)
            check_profile_priority(soap)
            endpoint = "http://127.0.0.1:8080/onvif/event_service"
            properties = soap("GetEventProperties", service="event")
            check_filter_dialects(properties)
            check_filter_faults(endpoint, schema=soap.fault)
            check_event_descriptions(properties)
            check_config_events(soap, endpoint)
            check_lifecycle_events(soap, endpoint)
            names = {node.tag.rsplit("}", 1)[-1] for node in properties.iter()}
            assert {"RecordingConfig", "JobState", "Receiver", "ChangeState", "ConnectionFailed"} <= names
            for name, field_name, field_type in (
                    ("JobState", "RecordingJobToken", "tt:RecordingJobReference"),
                    ("ConnectionFailed", "ReceiverToken", "tt:ReferenceToken")):
                description = next(node for node in properties.iter() if node.tag.rsplit("}", 1)[-1] == name)
                assert any(item.get("Name") == field_name and item.get("Type") == field_type
                           for item in description.findall(f".//{{{T}}}SimpleItemDescription"))
                if name == "JobState":
                    data, = description.findall(f".//{{{T}}}Data")
                    state, = data.findall(f"{{{T}}}SimpleItemDescription")
                    info, = data.findall(f"{{{T}}}ElementItemDescription")
                    assert state.attrib == {"Name": "State", "Type": "xsd:string"}
                    assert info.attrib == {"Name": "Information", "Type": "tt:RecordingJobStateInformation"}
            subscribed = event_call(endpoint, "CreatePullPointSubscription")
            subscription = subscribed.findtext(f".//{{{A}}}Address")
            try:
                check_events(soap, subscription)
            finally:
                event_call(subscription, "Unsubscribe")
            check_filtered_job_events(soap, endpoint, config / "recording_archive.json")
            check_a62_job_state_polls(soap, endpoint)
            for transport in ("UDP", "RTSP", "HTTP"):
                check_receiver_priority(soap, transport)
            check_receiver_lifecycle(soap)
            if args.ipv6_interface:
                check_link_local_receiver(soap, endpoint, args.ipv6_interface)
            else:
                print("SKIP link-local IPv6 ingest (pass --ipv6-interface)")
            check_receiver_loss(soap, args.binary, config, path)
            check_default_receiver_priority(soap, 8554)

        settings["advertised"]["rtsp_port"] = 18554
        common.write_text(json.dumps(settings))
        event_settings["GetEventProperties"]["ReadResponseFromFile"] = True
        event_config.write_text(json.dumps(event_settings))
        response_file = config / event_settings["GetEventProperties"]["ResponseFilePath"]
        legacy_properties = response_file.read_text().replace(
            "<ns12:MessageContentFilterDialect/>",
            "<ns12:MessageContentFilterDialect>urn:legacy</ns12:MessageContentFilterDialect>")
        response_file.write_text(legacy_properties)
        with running(args.binary, config, path / "advertised-override.log"):
            static_properties = soap("GetEventProperties", service="event")
            check_filter_dialects(static_properties)
            topic_set = f"{{http://docs.oasis-open.org/wsn/t-1}}TopicSet"
            parser = etree.XMLParser(remove_blank_text=True)
            served = etree.fromstring(etree.tostring(static_properties), parser).find(topic_set)
            configured = etree.fromstring(legacy_properties.encode(), parser).find(f".//{topic_set}")
            assert etree.tostring(served, method="c14n", exclusive=True) == etree.tostring(
                configured, method="c14n", exclusive=True)
            print("PASS configured static EventProperties dialect normalization and preserved topic set")
            check_default_receiver_priority(soap, 18554)


if __name__ == "__main__":
    main()
