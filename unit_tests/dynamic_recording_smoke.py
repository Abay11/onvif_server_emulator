#!/usr/bin/env python3
"""Exercise dynamic Recording Control and Receiver SOAP using the pinned ONVIF contract."""
import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time
from urllib.parse import urlsplit
from xml.sax.saxutils import escape

from event_delivery_smoke import A, T, W, call as event_call, pull
from network_smoke import Rtsp
from recording_storage_smoke import (
    ROOT, SERVICE, TT, Soap, coverage, field, find_recordings, job_mode, page, recording_page,
    replay_uri, rtsp_clock, running, search, selectors, topic, values,
)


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
    return record(soap, "GetRecordingJobState", field("JobToken", token)).findtext(f".//{{{TT}}}State")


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
    assert matching("tns1:Receiver/ChangeState", "ReceiverToken", remote)
    failures = matching("tns1:Receiver/ConnectionFailed", "ReceiverToken", remote)
    assert failures
    for message in failures:
        for value in message.findall(f".//{{{T}}}SimpleItem"):
            assert "example-password" not in value.get("Value") and "example-secret" not in value.get("Value")
    receiver(soap, "DeleteReceiver", field("ReceiverToken", remote))
    record(soap, "DeleteRecording", recording)
    print("PASS PullPoint lifecycle, synchronization, failed mutation, and credential-safe Receiver events")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--contract", type=Path, required=True)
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
        with running(args.binary, config, path / "server.log"):
            check_capabilities(soap)
            check_recording(soap)
            check_tracks(soap)
            check_profile_priority(soap)
            endpoint = "http://127.0.0.1:8080/onvif/event_service"
            properties = soap("GetEventProperties", service="event")
            names = {node.tag.rsplit("}", 1)[-1] for node in properties.iter()}
            assert {"RecordingConfig", "JobState", "Receiver", "ChangeState", "ConnectionFailed"} <= names
            for name, field_name, field_type in (
                    ("JobState", "RecordingJobToken", "tt:RecordingJobReference"),
                    ("ConnectionFailed", "ReceiverToken", "tt:ReferenceToken")):
                description = next(node for node in properties.iter() if node.tag.rsplit("}", 1)[-1] == name)
                assert any(item.get("Name") == field_name and item.get("Type") == field_type
                           for item in description.findall(f".//{{{T}}}SimpleItemDescription"))
            subscribed = event_call(endpoint, "CreatePullPointSubscription")
            subscription = subscribed.findtext(f".//{{{A}}}Address")
            try:
                check_events(soap, subscription)
            finally:
                event_call(subscription, "Unsubscribe")
            for transport in ("UDP", "RTSP", "HTTP"):
                check_receiver_priority(soap, transport)
            check_receiver_loss(soap, args.binary, config, path)


if __name__ == "__main__":
    main()
