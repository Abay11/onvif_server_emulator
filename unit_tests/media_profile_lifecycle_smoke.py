#!/usr/bin/env python3
"""Exercise the shared Media and Media2 profile inventory on a disposable topology."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from urllib.parse import urlsplit
from xml.sax.saxutils import escape

from https_smoke import request, values
from network_smoke import Rtsp
from rtsp_backchannel_smoke import Stream, TT, configure, expect_capture, verify_pcm
from rtsp_forward_audio_smoke import AAL2, PCMA, PCMU, RFC, SOURCE, element, set_encoder
from rtsp_http_smoke import NAMESPACES, ROOT, SCHEMAS, setup, soap

MEDIA, MEDIA2 = SERVICES = ("media", "media2")
OUTPUT = "AudioOutputConfig_Channel0"
DECODER = "AudioDecoderConfig_Channel0"
SECOND_SOURCE = "OtherSource"
MAIN = "ProfileToken0"


def call(service, operation, body="", expected=200):
    return soap("http", 8080, service, operation, body, expected=expected)


def operation_node(root, service, name):
    return root.find(f".//{{{NAMESPACES[service]}}}{name}")


def fault(root, *codes):
    assert [value.split(":")[-1] for value in values(root, "Value")] == list(codes), codes


def reference(kind, token=None):
    return f"<t:Configuration>{element('Type', kind)}{element('Token', token) if token else ''}</t:Configuration>"


def create(service, token=None, references="", expected=200):
    name = "Temporary <profile>"
    body = element("Name", escape(name))
    if token is not None:
        body += element("Token", escape(token))
    response = call(service, "CreateProfile", body + references, expected)
    if expected != 200:
        return response
    if service == MEDIA2:
        return operation_node(response, service, "Token").text
    profile = operation_node(response, service, "Profile")
    actual = profile.get("token")
    assert actual and (token is None or actual == token)
    assert profile.attrib == {"token": actual, "fixed": "false"}
    assert [(item.tag, item.text) for item in profile] == [(f"{{{TT}}}Name", name)]
    return actual


def delete(service, token, expected=200):
    response = call(service, "DeleteProfile", element("ProfileToken" if service == MEDIA else "Token", token), expected)
    if expected == 200:
        assert len(operation_node(response, service, "DeleteProfileResponse")) == 0
    return response


def profile(service, token, expected=200):
    if service == MEDIA:
        response = call(service, "GetProfile", element("ProfileToken", token), expected)
        return operation_node(response, service, "Profile") if expected == 200 else response
    response = call(service, "GetProfiles", element("Token", token) + element("Type", "All"), expected)
    return operation_node(response, service, "Profiles") if expected == 200 else response


def configuration(service, kind, token):
    suffix = "Configuration" if service == MEDIA else "Configurations"
    response = call(service, "Get" + kind + suffix, element("ConfigurationToken", token))
    item = operation_node(response, service, suffix)
    assert item is not None and item.get("token") == token
    return item


def counts(kind, token):
    return [int(values(configuration(service, kind, token), "UseCount")[0]) for service in SERVICES]


def association(profile_token, kind, token):
    for service in SERVICES:
        node = profile(service, profile_token)
        namespace, field = (TT, f"{kind}Configuration") if service == MEDIA else (NAMESPACES[service], kind)
        config = node.find(f".//{{{namespace}}}{field}")
        assert (config.get("token") if config is not None else None) == token, (service, kind, token)


def change(service, action, profile_token, kind, token=None, expected=200):
    body = element("ProfileToken", profile_token)
    if service == MEDIA2:
        return call(service, action + "Configuration", body + reference(kind, token), expected)
    if token is not None:
        body += element("ConfigurationToken", token)
    return call(service, action + kind + "Configuration", body, expected)


def options(service, kind, field, token):
    return call(service, f"Get{kind}ConfigurationOptions", element(field, token))


def set_config(service, kind, token, name, fields="", expected=200):
    body = (f'<t:Configuration xmlns:tt="{TT}" token="{token}"><tt:Name>{name}</tt:Name>'
            f"<tt:UseCount>999</tt:UseCount>{fields}</t:Configuration>")
    if service == MEDIA:
        body += element("ForcePersistence", "false")
    return call(service, f"Set{kind}Configuration", body, expected)


@contextmanager
def running(binary, config):
    with (config.parent / "server.log").open("w+") as log:
        process = subprocess.Popen([binary, str(config)], stdout=log, stderr=subprocess.STDOUT)
        try:
            for _ in range(150):
                assert process.poll() is None, "Server exited at startup"
                try:
                    with socket.create_connection(("127.0.0.1", 8080), timeout=.2):
                        break
                except OSError:
                    time.sleep(.1)
            else:
                raise AssertionError("Server did not start")
            yield
        except BaseException:
            log.seek(0)
            print(log.read()[-6000:], file=sys.stderr)
            raise
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def capacity(expected):
    for service in SERVICES:
        response = call(service, "GetServiceCapabilities")
        assert int(operation_node(response, service, "ProfileCapabilities").get("MaximumNumberOfProfiles")) == expected


def absent(token):
    for service in SERVICES:
        fault(profile(service, token, 400), "Sender", "InvalidArgVal", "NoProfile")


def lifecycle(path):
    capacity(5)
    before = path.read_bytes()
    for service in SERVICES:
        fault(call(service, "CreateProfile", expected=400), "Sender", "WellFormed")
        fault(call(service, "DeleteProfile", expected=400), "Sender", "WellFormed")
        fault(delete(service, "unknown", 400), "Sender", "InvalidArgVal", "NoProfile")
        fault(delete(service, MAIN, 400), "Sender", "Action", "DeletionOfFixedProfile")
    fault(call(MEDIA, "CreateProfile", element("Token", "out-of-order") + element("Name", "Name"), 400),
          "Sender", "WellFormed")
    fault(create(MEDIA2, references=reference("AudioSource", "unknown"), expected=400),
          "Sender", "InvalidArgVal", "NoConfig")
    assert path.read_bytes() == before

    with ThreadPoolExecutor() as pool:
        def attempt(service):
            # Capture the HTTP status without assuming which request wins the final slot.
            namespace = NAMESPACES[service]
            body = (f'<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:t="{namespace}">'
                    f'<s:Body><t:CreateProfile>{element("Name", service)}</t:CreateProfile></s:Body></s:Envelope>')
            return request("http", 8080, f"/onvif/{service}_service", body, {"Content-Type": "application/soap+xml"})
        answers = dict(zip(SERVICES, pool.map(attempt, SERVICES)))
    assert sorted(result[0] for result in answers.values()) == [200, 500]
    winner = next(service for service, response in answers.items() if response[0] == 200)
    other = MEDIA2 if winner == MEDIA else MEDIA
    result = ET.fromstring(answers[winner][2])
    token = (operation_node(result, MEDIA, "Profile").get("token") if winner == MEDIA
             else operation_node(result, MEDIA2, "Token").text)
    fault(ET.fromstring(answers[other][2]), "Receiver", "Action", "MaxNVTProfiles")
    full = path.read_bytes()
    fault(create(MEDIA, token=token, expected=400), "Sender", "InvalidArgVal", "ProfileExists")
    for service in SERVICES:
        fault(create(service, expected=500), "Receiver", "Action", "MaxNVTProfiles")
    assert path.read_bytes() == full
    capacity(5)
    delete(other, token)
    absent(token)
    freed = create(winner)
    delete(other, freed)
    absent(freed)


def forward_associations(path, profile_token, attach_service, other):
    for kind, original, replacement in (("AudioSource", SOURCE, SECOND_SOURCE), ("AudioEncoder", PCMU, PCMA)):
        initial, previous = counts(kind, original), counts(kind, replacement)
        for _ in range(2):
            change(attach_service, "Add", profile_token, kind, original)
            association(profile_token, kind, original)
            assert counts(kind, original) == [count + 1 for count in initial]
        change(other, "Add", profile_token, kind, replacement)
        association(profile_token, kind, replacement)
        assert counts(kind, original) == initial
        assert counts(kind, replacement) == [count + 1 for count in previous]
        saved = path.read_bytes()
        fault(change(other, "Add", profile_token, kind, original + "_1", 400),
              "Receiver", "Action", "ConfigurationConflict")
        assert path.read_bytes() == saved and counts(kind, replacement) == [count + 1 for count in previous]
        change(attach_service, "Remove", profile_token, kind)
        association(profile_token, kind, None)
        assert counts(kind, replacement) == previous
        compatible = element("ProfileToken", profile_token)
        for service, operation in ((MEDIA, f"GetCompatible{kind}Configurations"),
                                   (MEDIA2, f"Get{kind}Configurations")):
            response = call(service, operation, compatible)
            tokens = {node.get("token") for node in response.iter() if node.get("token")}
            assert {original, replacement} <= tokens and original + "_1" not in tokens
    saved = json.loads(path.read_text())
    assert any(p["token"] == profile_token for p in saved["channels"][0]["media"]["MediaProfiles"])


def attached_profile_settings(path, token):
    for service, peer, label, output_level, input_token in (
            (MEDIA, MEDIA2, "legacy", 80, "OtherInput"), (MEDIA2, MEDIA, "modern", 100, "AudioSource0")):
        for kind, config, fields, field, result in (
                ("AudioSource", SOURCE, f"<tt:SourceToken>{input_token}</tt:SourceToken>", "SourceToken", input_token),
                ("AudioOutput", OUTPUT,
                 f"<tt:OutputToken>AudioOutput_Channel0</tt:OutputToken><tt:OutputLevel>{output_level}</tt:OutputLevel>",
                 "OutputLevel", str(output_level)),
                ("AudioDecoder", DECODER, "", None, None)):
            initial = counts(kind, config)
            for selector, value in (("ProfileToken", token), ("ConfigurationToken", config)):
                advertised = options(service, kind, selector, value)
                if kind == "AudioSource":
                    assert input_token in values(advertised, "InputTokensAvailable")
                if kind == "AudioOutput":
                    assert values(advertised, "OutputTokensAvailable") == ["AudioOutput_Channel0"]
                    low, high = map(int, values(advertised, "Min") + values(advertised, "Max"))
                    assert low <= output_level <= high
                if kind == "AudioDecoder":
                    assert "64" in values(advertised, "Items")
            set_config(service, kind, config, f"{label} {kind}", fields)
            for endpoint in (service, peer):
                item = configuration(endpoint, kind, config)
                assert values(item, "Name") == [f"{label} {kind}"]
                if field:
                    assert values(item, field) == [result]
            assert counts(kind, config) == initial
            media = json.loads(path.read_text())["channels"][0]["media"]
            persisted = next(item for item in media[kind] if item["token"] == config)
            assert persisted["Name"] == f"{label} {kind}"
            if field:
                assert str(persisted[field]) == result
    for service in SERVICES:
        exact = options(service, "AudioEncoder", "ConfigurationToken", AAL2)
        assert values(exact, "Encoding") == ["G726"]
        assert set(values(exact, "Items")) == {"8", "16", "24", "32", "40"}
        scoped = options(service, "AudioEncoder", "ProfileToken", token)
        assert values(scoped, "Encoding") == ["G711" if service == MEDIA else "PCMU"]
        advertised_bitrate, advertised_rate = map(int, values(scoped, "Items"))
        assert (advertised_bitrate, advertised_rate) == (64, 8)
        set_encoder(service, PCMU, values(scoped, "Encoding")[0], advertised_bitrate)
        association(token, "AudioEncoder", PCMU)

    change(MEDIA2, "Add", token, "AudioEncoder", AAL2)
    for service in SERVICES:
        scoped = options(service, "AudioEncoder", "ProfileToken", token)
        assert values(scoped, "Encoding") == ["G726"]
        assert set(values(scoped, "Items")) == {"8", "16", "24", "32", "40"}
    counts_before = counts("AudioEncoder", AAL2)
    for service, bitrate in ((MEDIA, 16), (MEDIA2, 24)):
        scoped = options(service, "AudioEncoder", "ProfileToken", token)
        assert str(bitrate) in values(scoped, "Items")
        set_encoder(service, AAL2, values(scoped, "Encoding")[0], bitrate)
        for endpoint in SERVICES:
            assert values(configuration(endpoint, "AudioEncoder", AAL2), "Bitrate") == [str(bitrate)]
        assert counts("AudioEncoder", AAL2) == counts_before

    saved = path.read_bytes()
    initial = {(kind, config): counts(kind, config) for kind, config in
               (("AudioSource", SOURCE), ("AudioEncoder", AAL2), ("AudioOutput", OUTPUT), ("AudioDecoder", DECODER))}
    fault(set_config(MEDIA2, "AudioSource", SOURCE, "Rejected", "<tt:SourceToken>AudioSource0_1</tt:SourceToken>", 400),
          "Sender", "InvalidArgVal", "ConfigModify")
    fault(set_encoder(MEDIA, AAL2, "G726", 48, expected=400), "Sender", "InvalidArgVal", "ConfigModify")
    fault(set_config(MEDIA2, "AudioOutput", OUTPUT, "Rejected",
                     "<tt:OutputToken>AudioOutput_Channel0</tt:OutputToken><tt:OutputLevel>101</tt:OutputLevel>", 400),
          "Sender", "InvalidArgVal", "ConfigModify")
    fault(set_config(MEDIA, "AudioDecoder", "unknown", "Rejected", expected=400),
          "Sender", "InvalidArgVal", "NoConfig")
    assert path.read_bytes() == saved
    assert all(counts(kind, config) == count for (kind, config), count in initial.items())
    change(MEDIA, "Add", token, "AudioEncoder", PCMU)


def uri(service, token, expected=200):
    request = (setup("RTSP") if service == MEDIA else element("Protocol", "RtspUnicast")) + element("ProfileToken", token)
    response = call(service, "GetStreamUri", request, expected)
    return values(response, "Uri")[0] if expected == 200 else response


def verify_live(token, captures):
    address = uri(MEDIA, token)
    assert address == uri(MEDIA2, token)
    for variant, encoding in ((PCMA, "PCMA"), (RFC, "G726-32"), (AAL2, "AAL2-G726-24"), (PCMU, "PCMU")):
        change(MEDIA if variant in (RFC, PCMU) else MEDIA2, "Add", token, "AudioEncoder", variant)
        association(token, "AudioEncoder", variant)
        rtsp = Rtsp("127.0.0.1", 8554)
        try:
            _, sdp = rtsp.request("DESCRIBE", address, "Accept: application/sdp\r\n")
            assert f" {encoding}/8000".encode() in sdp, sdp
        finally:
            rtsp.socket.close()
    original = set(captures.iterdir())
    with Stream(urlsplit(address).path, "tcp") as stream:
        assert len(stream.forward) == 2
        stream.play()
        stream.verify_forward()
        stream.send(0)
        stream.teardown()
    verify_pcm(expect_capture(captures, original, 0, "raw").read_bytes(), 0)
    return address


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/main")
    parser.add_argument("--contract", type=Path)
    args = parser.parse_args()
    binary = str(args.binary.resolve())
    if args.contract:
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_service_schema
        for service, version in ((MEDIA, 10), (MEDIA2, 20)):
            SCHEMAS[service] = load_service_schema(args.contract, f"wsdl/ver{version}/media/wsdl/media.wsdl", "26.06")

    with tempfile.TemporaryDirectory(prefix="onvif-lifecycle-") as directory:
        config, captures = configure(Path(directory), False)
        path = config / "channels.config"
        topology = json.loads(path.read_text())
        topology["channels"] = topology["channels"][:2]
        media = topology["channels"][0]["media"]
        media["AudioSources"].append({"Token": "OtherInput"})
        media["AudioSource"].append({"token": SECOND_SOURCE, "Name": "Second input",
                                     "UseCount": 0, "SourceToken": "OtherInput"})
        path.write_text(json.dumps(topology))
        with running(binary, config):
            capacity(4)
            for service in SERVICES:
                fault(create(service, expected=500), "Receiver", "Action", "MaxNVTProfiles")
        settings_path = config / "media2.config"
        settings = json.loads(settings_path.read_text())
        settings["GetServiceCapabilities2"]["ProfileCapabilities"]["MaximumNumberOfProfiles"] = 5
        settings_path.write_text(json.dumps(settings))

        with running(binary, config):
            lifecycle(path)
            token = create(MEDIA, "Client.profile-12")
            for service in SERVICES:
                assert profile(service, token).get("token") == token
            assert json.loads(path.read_text())["unassignedProfiles"][0]["token"] == token
            print("PASS lifecycle faults, shared capacity, concurrent last slot and slot reuse", flush=True)

        with running(binary, config):
            forward_associations(path, token, MEDIA2, MEDIA)
            change(MEDIA2, "Add", token, "AudioSource", SOURCE)
        with running(binary, config):
            association(token, "AudioSource", SOURCE)
            change(MEDIA2, "Remove", token, "AudioSource")
            fault(change(MEDIA2, "Add", token, "AudioSource", SOURCE + "_1", 400),
                  "Receiver", "Action", "ConfigurationConflict")
            delete(MEDIA2, token)
            absent(token)
            token = create(MEDIA2, references=reference("All") + reference("VideoSource", "VideoSrcConfigToken0"))
            forward_associations(path, token, MEDIA, MEDIA2)
            association(token, "VideoSource", "VideoSrcConfigToken0")

        with running(binary, config):
            association(token, "VideoSource", "VideoSrcConfigToken0")
            for service in SERVICES:
                fault(uri(service, token, 400), "Receiver", "Action", "IncompleteConfiguration")
            change(MEDIA, "Add", token, "AudioSource", SOURCE)
            change(MEDIA2, "Add", token, "AudioEncoder", PCMU)
            fault(change(MEDIA2, "Add", token, "AudioDecoder", DECODER, 400),
                  "Receiver", "Action", "ConfigurationConflict")
            change(MEDIA, "Add", token, "AudioDecoder", DECODER)
            change(MEDIA2, "Add", token, "AudioOutput", OUTPUT)
            change(MEDIA, "Remove", token, "AudioDecoder")
            change(MEDIA2, "Add", token, "AudioDecoder", DECODER)
            association(token, "AudioOutput", OUTPUT)
            association(token, "AudioDecoder", DECODER)
            attached_profile_settings(path, token)
            change(MEDIA2, "Add", token, "VideoEncoder", "VideoEncoderToken0")
            print("PASS cross-service attachments, ownership, use counts and setting writes", flush=True)

        with running(binary, config):
            for service in SERVICES:
                for kind, config_token in (("AudioSource", SOURCE), ("AudioOutput", OUTPUT), ("AudioDecoder", DECODER)):
                    assert values(configuration(service, kind, config_token), "Name") == ["modern " + kind]
                assert values(configuration(service, "AudioEncoder", AAL2), "Bitrate") == ["24"]
            address = verify_live(token, captures)
            unrelated = uri(MEDIA2, "ProfileToken0_1")
            with Stream(urlsplit(unrelated).path, "tcp") as stream:
                stream.play()
                stream.verify_forward()
                delete(MEDIA, token)
                stream.verify_forward()
                stream.teardown()
            absent(token)
            rtsp = Rtsp("127.0.0.1", 8554)
            try:
                rtsp.request("DESCRIBE", address, "Accept: application/sdp\r\n", expected=404)
            finally:
                rtsp.socket.close()

        with running(binary, config):
            absent(token)
            assert counts("AudioEncoder", PCMU) == [1, 1]
            assert counts("AudioSource", SOURCE) == [1, 1]
        print("PASS restart readback, usable shared RTSP URI, forward and tagged audio, deletion isolation", flush=True)


if __name__ == "__main__":
    main()
