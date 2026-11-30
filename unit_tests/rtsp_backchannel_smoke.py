#!/usr/bin/env python3
"""Test ONVIF audio negotiation, captures, and channel isolation against a source build."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
import wave

from https_smoke import values
from network_smoke import Rtsp, udp_pair
from rtsp_http_smoke import CONTEXT, ROOT, SCHEMAS, TunnelSocket, setup, soap

TAG = "Require: www.onvif.org/ver20/backchannel\r\n"
TT = "http://www.onvif.org/ver10/schema"
# The independent reference used FFmpeg's g726le encoder and decoder at 8 kHz.
# Each packet represents 160 samples. The hashes cover the first decoded packet.
VECTORS = {
    98: ("54555515bafbfe03511000b0eebecf03450400eceebec84c07010dbfbb2f3243101dc3ecbbbf3c07",
         "d715b0604c3069963d8d4fca9e5365a7c570d81e7445cfdb3bb0be86f28364f9"),
    99: ("dfb66ddbb6e56e59b7aefd3fd224494992bb2debb6b6fd479a22294a1ebba5dbbab66f5d8ba448d7e3b7665dd7f69d649114e973eebbe6dbdb7d7ce9",
         "bbedc7eaa5fa12097bbbb51a1f6efa3cc8d6de369247167db3fe48dcca558f5d"),
    100: ("7f777777774623dfbcaaaabbcbdcfe21545645443422ffcdaaaababbcced2e32554644444211efbcaaaabbbbdded2f43654435342311debc9aaccbdbdcef21445545345311e1c1bbd9babcdcfcfe2245",
          "24ee0bfb6450f0f4277b0c3d803415a2f19ba467ed1204aa29ca5a18b1cb81a2"),
    101: ("ffbdf7de7befbd774ad8f95a6bedbd1867cdff2807a594123ac71412becef75a6befc539ebee453129a584d039c690f1b9c6d7da6bf1d539771e844147a174d031c58cffb5bed7de7b71c65bff2e8a410921848c41e48fb175be16df7b37d69b7f5ec829",
          "749852432ed16a7fadfcc05881a16d2691a59efba94c9aec1781b530f527bbf4"),
}
for payload, codeword, sample in ((0, 0x80, 32124), (8, 0xaa, 32256)):
    VECTORS[payload] = (bytes([codeword] * 160).hex(), hashlib.sha256(struct.pack("<160h", *[sample] * 160)).hexdigest())
MAPPINGS = {0: "PCMU", 8: "PCMA", **dict(zip(range(98, 102), ("G726-16", "G726-24", "G726-32", "G726-40")))}


def clone_channel(template, index):
    # Scope each identity and its references while retaining shared synthetic producer settings.
    rewrite = {template["token"]: f"Channel{index}", template["videoSource"]["token"]: f"VideoSource{index}"}
    for group in template["media"].values():
        for entry in group:
            for key in ("token", "Token", "NodeToken"):
                if key in entry:
                    rewrite[entry[key]] = f"{entry[key]}_{index}"

    def visit(value):
        if isinstance(value, str):
            return rewrite.get(value, value)
        if isinstance(value, dict):
            return {k: visit(v) for k, v in value.items()}
        if isinstance(value, list):
            return [visit(v) for v in value]
        return value
    return visit(template)


def configure(directory, speaker):
    config = directory / "configs"
    shutil.copytree(ROOT / "server_configs", config)
    common = config / "common.config"
    settings = json.loads(common.read_text())
    settings.update(authentication="none")
    common.write_text(json.dumps(settings))
    discovery = config / "discovery.config"
    settings = json.loads(discovery.read_text())
    settings["interface_ipv4"] = "127.0.0.1"
    discovery.write_text(json.dumps(settings))
    topology = config / "channels.config"
    document = json.loads(topology.read_text())
    template = document["channels"][0]
    document["channels"] += [clone_channel(template, i) for i in range(1, 5 if speaker else 4)]
    captures = directory / "captures"
    captures.mkdir()
    (captures / "mp3").mkdir()
    for i, channel in enumerate(document["channels"]):
        media = channel["media"]
        if i == 3:
            channel["audioOutput"] = {"mode": "disabled"}
            for kind in ("AudioOutput", "AudioDecoder"):
                media.pop(kind)
                for profile in media["MediaProfiles"]:
                    profile.pop(kind)
            continue
        channel["audioOutput"] = {"mode": "speaker"} if i == 4 else {
            "mode": "file", "directory": str(captures / "mp3" if i == 2 else captures), "format": ("raw", "wav", "mp3")[i]}
        output = f"AudioOutputConfig_Channel{i}"
        decoder = f"AudioDecoderConfig_Channel{i}"
        media["AudioOutput"] = [{"token": output, "Name": "Audio output",
                                 "OutputToken": f"AudioOutput_Channel{i}", "OutputLevel": 20 if i == 4 else 100}]
        media["AudioDecoder"] = [{"token": decoder, "Name": "Audio decoder"}]
        for profile in media["MediaProfiles"]:
            profile.update(AudioOutput=output, AudioDecoder=decoder)
    topology.write_text(json.dumps(document))
    return config, captures


def stream_path(service, token, transport, context=None):
    scheme, port = ("https", 8443) if transport == "https" else ("http", 8080)
    tunnel = transport in ("http", "https")
    body = (f"<t:Protocol>{'RtspOverHttp' if tunnel else 'RTSP'}</t:Protocol>" if service == "media2"
            else setup("HTTP" if tunnel else "RTSP"))
    result = soap(scheme, port, service, "GetStreamUri", body + f"<t:ProfileToken>{token}</t:ProfileToken>", context)
    return urlsplit(values(result, "Uri")[0]).path


class Stream:
    def __init__(self, path, transport, expected=200):
        self.path, self.transport = path, transport
        self.udp = transport == "udp"
        self.port = {"http": 8080, "https": 8443}.get(transport, 8554)
        self.uri = f"rtsp://127.0.0.1:{self.port}{path}"
        self.cleanup = ExitStack()
        try:
            if transport in ("http", "https"):
                self.rtsp = Rtsp.__new__(Rtsp)
                self.rtsp.socket = TunnelSocket(transport, self.port, path)
                self.rtsp.buffer, self.rtsp.sequence = b"", 0
            else:
                self.rtsp = Rtsp("127.0.0.1", self.port)
            self.cleanup.callback(self.rtsp.socket.close)
            answer, sdp = self.rtsp.request("DESCRIBE", self.uri, "Accept: application/sdp\r\n" + TAG, expected)
            if expected == 551:
                assert "unsupported: www.onvif.org/ver20/backchannel" in answer.lower(), answer
                return
            medias = re.split(r"(?m)^m=", sdp.decode())[1:]
            backchannel = [part for part in medias if "a=sendonly" in part]
            assert len(backchannel) == 1, sdp
            self.receive = self.control(backchannel[0])
            formats = backchannel[0].splitlines()[0].split()
            assert formats[:3] == ["audio", "0", "RTP/AVP"] and set(map(int, formats[3:])) == set(MAPPINGS), sdp
            mappings = dict((int(pt), codec) for pt, codec in re.findall(r"(?m)^a=rtpmap:(\d+) ([^/]+)/8000", backchannel[0]))
            assert mappings == MAPPINGS, sdp
            self.forward = [self.control(part) for part in medias if "a=recvonly" in part]
            assert len(self.forward) + 1 == len(medias), sdp
            self.session = None
            self.forward_sockets = []
            self.next_sequence = 100
        except BaseException:
            self.cleanup.close()
            raise

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.cleanup.close()

    @staticmethod
    def control(section):
        return re.search(r"(?m)^a=control:(.+)", section).group(1).strip()

    def session_header(self):
        return f"Session: {self.session}\r\n" if self.session else ""

    def setup(self, track, index, expected=200):
        if self.udp:
            sockets, port = udp_pair()
            for sock in sockets:
                self.cleanup.callback(sock.close)
            transport = f"RTP/AVP;unicast;client_port={port}-{port + 1}"
        else:
            transport = f"RTP/AVP/TCP;unicast;interleaved={index * 2}-{index * 2 + 1}"
        uri = track if "://" in track else f"{self.uri}/{track}"
        response, _ = self.rtsp.request("SETUP", uri, TAG + f"Transport: {transport}\r\n" + self.session_header(), expected)
        if expected != 200:
            return
        self.session = re.search(r"Session:\s*([^;\r\n]+)", response, re.I).group(1)
        timeout = re.search(r"Session:[^\r\n]*;\s*timeout=(\d+)", response, re.I)
        self.session_timeout = int(timeout.group(1)) if timeout else 60
        if self.udp:
            port = int(re.search(r"server_port=(\d+)", response).group(1))
            return sockets[0], port
        return int(re.search(r"interleaved=(\d+)", response).group(1)), None

    def play(self, with_forward=True):
        if with_forward:
            self.forward_sockets = [self.setup(track, i)[0] for i, track in enumerate(self.forward)]
        self.input, self.server_port = self.setup(self.receive, len(self.forward_sockets))
        self.rtsp.request("PLAY", self.uri, TAG + self.session_header())

    def send(self, payload_type, count=12, packet_bytes=None):
        payload = bytes.fromhex(VECTORS[payload_type][0]) if packet_bytes is None else packet_bytes
        for _ in range(count):
            n = self.next_sequence
            self.next_sequence += 1
            rtp = struct.pack("!BBHII", 0x80, payload_type, n, (n - 100) * 160, 0x12ABCDEF) + payload
            if self.udp:
                self.input.sendto(rtp, ("127.0.0.1", self.server_port))
            else:
                self.rtsp.socket.sendall(struct.pack("!BBH", 36, self.input, len(rtp)) + rtp)
            time.sleep(.02)

    def verify_forward(self):
        if self.udp:
            packets = [sock.recv(65536) for sock in self.forward_sockets]
        else:
            packets = []
            remaining = set(self.forward_sockets)
            while remaining:
                channel, packet = self.rtsp.interleaved()
                if channel in remaining:
                    remaining.remove(channel)
                    packets.append(packet)
        assert all(len(packet) > 12 and packet[0] >> 6 == 2 for packet in packets)

    def teardown(self):
        self.rtsp.request("TEARDOWN", self.uri, TAG + self.session_header())


def expect_capture(directory, original, channel, suffix, timeout=4):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        created = set(directory.glob(f"Channel{channel}-*.{suffix}")) - original
        if created:
            assert len(created) == 1, created
            return created.pop()
        time.sleep(.05)
    raise AssertionError(f"Channel {channel} did not finalize capture ({suffix}), files={list(directory.iterdir())}")


def verify_pcm(data, payload):
    assert len(data) >= 320, len(data)
    actual = hashlib.sha256(data[:320]).hexdigest()
    assert actual == VECTORS[payload][1], (payload, actual, VECTORS[payload][1], data[:32].hex())


def verify_soap(config):
    def call(service, operation, body="", expected=200):
        return soap("http", 8080, service, operation, body, expected=expected)

    profile = "<t:ProfileToken>ProfileToken0</t:ProfileToken>"
    output = "AudioOutputConfig_Channel0"
    decoder = "AudioDecoderConfig_Channel0"
    token = f"<t:ConfigurationToken>{output}</t:ConfigurationToken>"
    options = call("media", "GetAudioOutputConfigurationOptions", token + profile)
    assert values(options, "OutputTokensAvailable") == ["AudioOutput_Channel0"]
    assert values(options, "Min") == ["0"] and values(options, "Max") == ["100"]
    assert not values(options, "SendPrimacyOptions")
    legacy = call("media", "GetAudioDecoderConfigurationOptions", profile)
    assert values(legacy, "Items") == ["64", "8", "16", "24", "32", "40", "8"]
    modern = call("media2", "GetAudioDecoderConfigurationOptions", profile)
    assert set(values(modern, "Encoding")) == set(MAPPINGS.values())
    disabled = "<t:ProfileToken>ProfileToken0_3</t:ProfileToken>"
    assert not values(call("media", "GetCompatibleAudioDecoderConfigurations", disabled), "UseCount")
    assert not values(call("media2", "GetAudioDecoderConfigurations", disabled), "UseCount")
    fault = call("media2", "GetAudioDecoderConfigurationOptions", disabled, expected=400)
    assert "ter:IncompatibleConfiguration" in values(fault, "Value")

    select = f"<t:ConfigurationToken>{decoder}</t:ConfigurationToken>"
    assert values(call("media", "GetAudioDecoderConfiguration", select), "UseCount") == ["2"]
    assert values(call("media2", "GetAudioDecoderConfigurations", select + profile), "UseCount") == ["2"]
    unknown = "<t:ConfigurationToken>missing</t:ConfigurationToken>"
    assert "ter:NoConfig" in values(call("media", "GetAudioOutputConfiguration", unknown, expected=400), "Value")
    cross = profile + "<t:ConfigurationToken>AudioDecoderConfig_Channel1</t:ConfigurationToken>"
    assert "ter:ConfigurationConflict" in values(call("media", "AddAudioDecoderConfiguration", cross, expected=400), "Value")
    remove_output = profile + "<t:Configuration><t:Type>AudioOutput</t:Type></t:Configuration>"
    assert "ter:ConfigurationConflict" in values(call("media2", "RemoveConfiguration", remove_output, expected=400), "Value")
    remove_decoder = profile + "<t:Configuration><t:Type>AudioDecoder</t:Type><t:Token>ignored</t:Token></t:Configuration>"
    call("media2", "RemoveConfiguration", remove_decoder)
    assert values(call("media", "GetAudioDecoderConfiguration", select), "UseCount") == ["1"]
    call("media2", "AddConfiguration", remove_decoder.replace("ignored", decoder))

    def setting(level, send_primacy=""):
        return (f'<t:Configuration xmlns:tt="{TT}" token="{output}"><tt:Name>Talkback</tt:Name>'
                '<tt:UseCount>0</tt:UseCount><tt:OutputToken>AudioOutput_Channel0</tt:OutputToken>'
                f'{send_primacy}<tt:OutputLevel>{level}</tt:OutputLevel></t:Configuration>')

    fault = call("media2", "SetAudioOutputConfiguration", setting(101), expected=400)
    assert "ter:ConfigModify" in values(fault, "Value")
    fault = call("media2", "SetAudioOutputConfiguration", setting(100, "<tt:SendPrimacy>half</tt:SendPrimacy>"), expected=400)
    assert "ter:ConfigModify" in values(fault, "Value")
    wrong_namespace = setting(100).replace("<tt:OutputLevel>", "<t:OutputLevel>").replace("</tt:OutputLevel>", "</t:OutputLevel>")
    assert "ter:ConfigModify" in values(call("media2", "SetAudioOutputConfiguration", wrong_namespace, expected=400), "Value")
    call("media", "SetAudioOutputConfiguration", setting(100) + "<t:ForcePersistence>false</t:ForcePersistence>")
    call("media2", "SetAudioDecoderConfiguration",
         f'<t:Configuration xmlns:tt="{TT}" token="{decoder}"><tt:Name>Talkback decoder</tt:Name>'
         '<tt:UseCount>0</tt:UseCount></t:Configuration>')
    assert values(call("media2", "GetAudioDecoderConfigurations", select + profile), "Name") == ["Talkback decoder"]
    assert values(call("media", "GetAudioOutputConfiguration", token), "UseCount") == ["2"]
    profile_media = call("media", "GetProfile", profile)
    assert values(profile_media, "OutputLevel") == ["100"]
    profile_media2 = call("media2", "GetProfiles", "<t:Token>ProfileToken0</t:Token><t:Type>AudioOutput</t:Type><t:Type>AudioDecoder</t:Type>")
    assert values(profile_media2, "OutputLevel") == ["100"]
    saved = json.loads((config / "channels.config").read_text())["channels"][0]["media"]
    assert saved["AudioOutput"][0]["Name"] == "Talkback" and saved["AudioDecoder"][0]["Name"] == "Talkback decoder"
    print("PASS Media and Media2 configuration, options, dependencies and persistence", flush=True)


def run(config, captures, binary, speaker, test_timeout):
    with open(config.parent / "server.log", "w+") as log:
        process = subprocess.Popen([binary, str(config)], stdout=log, stderr=log)
        try:
            for _ in range(120):
                if process.poll() is not None:
                    raise RuntimeError("Server exited during startup")
                try:
                    with socket.create_connection(("127.0.0.1", 8080), timeout=.15):
                        break
                except OSError:
                    time.sleep(.1)
            else:
                raise RuntimeError("Server never started")
            verify_soap(config)
            soap("http", 8080, "media", "AddMetadataConfiguration",
                 "<t:ProfileToken>ProfileToken0</t:ProfileToken><t:ConfigurationToken>MetadataToken0</t:ConfigurationToken>")
            main = stream_path("media", "ProfileToken0", "tcp")
            assert main == stream_path("media2", "ProfileToken0", "tcp")
            secondary = stream_path("media", "ProfileToken1", "tcp")
            inactive = stream_path("media2", "ProfileToken0_3", "tcp")
            with Stream(inactive, "tcp", expected=551):
                pass
            ordinary = Rtsp("127.0.0.1", 8554)
            try:
                _, sdp = ordinary.request("DESCRIBE", f"rtsp://127.0.0.1:8554{main}", "Accept: application/sdp\r\n")
                assert b"a=sendonly" not in sdp and sdp.count(b"m=audio") == 1, sdp
            finally:
                ordinary.socket.close()
            for payload, transport in zip((0, 8, 98, 99, 100, 101), ("tcp", "udp", "http", "https", "tcp", "udp")):
                original = set(captures.iterdir())
                assert main == stream_path("media2", "ProfileToken0", transport, CONTEXT)
                with Stream(main, transport) as stream:
                    assert len(stream.forward) == 3
                    stream.play()
                    stream.send(payload)
                    stream.verify_forward()
                    time.sleep(.4)
                    stream.teardown()
                verify_pcm(expect_capture(captures, original, 0, "raw").read_bytes(), payload)
                print(f"PASS {transport} {MAPPINGS[payload]}, forward video/audio/metadata and captured PCM", flush=True)

            original = set(captures.iterdir())
            with Stream(main, "tcp") as stream:
                stream.play(with_forward=False)
                stream.send(111, packet_bytes=b"unknown")
                stream.send(99, packet_bytes=b"partial")
                time.sleep(.4)
                stream.teardown()
            assert set(captures.iterdir()) == original

            original = set(captures.iterdir())
            wav = stream_path("media2", "ProfileToken0_1", "udp")
            with Stream(main, "tcp") as first, Stream(wav, "udp") as second:
                first.play(with_forward=False)
                second.play(with_forward=False)
                with Stream(secondary, "tcp") as competitor:
                    competitor.setup(competitor.receive, 0, expected=453)
                with ThreadPoolExecutor() as executor:
                    sent = [executor.submit(first.send, 0), executor.submit(second.send, 8)]
                    for future in sent:
                        future.result()
                time.sleep(.4)
                first.teardown()
                verify_pcm(expect_capture(captures, original, 0, "raw").read_bytes(), 0)
                assert not list(captures.glob("Channel1-*.wav"))
                second.send(8)
                time.sleep(.4)
            with wave.open(str(expect_capture(captures, original, 1, "wav")), "rb") as capture:
                assert (capture.getnchannels(), capture.getframerate(), capture.getsampwidth()) == (1, 8000, 2)
                verify_pcm(capture.readframes(160), 8)

            mp3 = stream_path("media", "ProfileToken0_2", "tcp")
            with Stream(mp3, "tcp") as stream:
                stream.play(with_forward=False)
                stream.send(0, count=24)
                time.sleep(.4)
                stream.teardown()
            encoded = expect_capture(captures / "mp3", original, 2, "mp3")
            subprocess.run(["gst-launch-1.0", "-q", "filesrc", f"location={encoded}", "!", "decodebin",
                            "!", "audioconvert", "!", "fakesink"], check=True, timeout=10)

            original = set(captures.iterdir())
            with Stream(mp3, "tcp") as failed, Stream(wav, "udp") as healthy:
                failed.play(with_forward=False)
                healthy.play(with_forward=False)
                (captures / "mp3").rename(captures / "mp3-unavailable")
                failed.send(0)
                healthy.send(8)
                time.sleep(.5)
                (captures / "mp3-unavailable").rename(captures / "mp3")
                log.seek(0)
                assert "Audio backchannel channel Channel2 destination" in log.read()
                try:
                    failed.rtsp.request("GET_PARAMETER", failed.uri, failed.session_header(), expected=454)
                except (EOFError, BrokenPipeError, ConnectionResetError):
                    pass
                with Stream(mp3, "tcp") as replacement:
                    replacement.play(with_forward=False)
                    replacement.teardown()
                healthy.teardown()
            with wave.open(str(expect_capture(captures, original, 1, "wav")), "rb") as capture:
                verify_pcm(capture.readframes(160), 8)

            if speaker:
                path = stream_path("media", "ProfileToken0_4", "tcp")
                with Stream(path, "tcp") as stream:
                    stream.play(with_forward=False)
                    stream.send(98, count=50)
                    time.sleep(.4)
                    stream.teardown()
                assert not list(captures.glob("Channel4-*"))
                log.seek(0)
                assert "Audio backchannel channel Channel4 destination" not in log.read()
                print("PASS speaker destination accepted audio on the default device", flush=True)

            audio_config = (f'<t:Configuration xmlns:tt="{TT}" token="AudioOutputConfig_Channel0">'
                            '<tt:Name>Talkback</tt:Name><tt:UseCount>0</tt:UseCount>'
                            '<tt:OutputToken>AudioOutput_Channel0</tt:OutputToken><tt:OutputLevel>{}</tt:OutputLevel>'
                            '</t:Configuration>')
            soap("http", 8080, "media2", "SetAudioOutputConfiguration", audio_config.format(50))
            original = set(captures.iterdir())
            with Stream(main, "tcp") as stream:
                stream.play(with_forward=False)
                stream.send(0)
                time.sleep(.4)
                stream.teardown()
            pcm = expect_capture(captures, original, 0, "raw").read_bytes()
            assert struct.unpack_from("<160h", pcm) == (16062,) * 160
            soap("http", 8080, "media2", "SetAudioOutputConfiguration", audio_config.format(100))

            output = "<t:ProfileToken>ProfileToken0</t:ProfileToken>"
            original = set(captures.iterdir())
            with Stream(main, "tcp") as active:
                active.play(with_forward=False)
                soap("http", 8080, "media", "RemoveAudioDecoderConfiguration", output)
                with Stream(main, "tcp", expected=551):
                    pass
                active.send(0)
                time.sleep(.4)
                active.teardown()
            verify_pcm(expect_capture(captures, original, 0, "raw").read_bytes(), 0)
            soap("http", 8080, "media2", "AddConfiguration", output +
                 "<t:Configuration><t:Type>AudioDecoder</t:Type><t:Token>AudioDecoderConfig_Channel0</t:Token></t:Configuration>")
            with Stream(main, "tcp"):
                pass
            print("PASS channel contention, concurrent captures, WAV/MP3, and profile updates", flush=True)

            if test_timeout:
                original = set(captures.iterdir())
                with Stream(main, "udp") as stream:
                    stream.play(with_forward=False)
                    stream.send(0)
                    finalized = expect_capture(captures, original, 0, "raw", timeout=stream.session_timeout + 15)
                    verify_pcm(finalized.read_bytes(), 0)
                    with Stream(secondary, "tcp") as replacement:
                        replacement.play(with_forward=False)
                        replacement.teardown()
                print("PASS timeout finalizes the capture and releases the channel", flush=True)

            original = set(captures.iterdir())
            with Stream(main, "tcp") as stream:
                stream.play(with_forward=False)
                stream.send(0)
                time.sleep(.4)
                process.terminate()
                assert process.wait(timeout=15) == 0
            verify_pcm(expect_capture(captures, original, 0, "raw").read_bytes(), 0)
            print("PASS destination failure isolation and capture finalization on shutdown", flush=True)
        except BaseException:
            log.seek(0)
            print(log.read()[-24000:])
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)


def verify_startup_failure(config, binary):
    def plugin_path(element):
        info = subprocess.check_output(["gst-inspect-1.0", element], text=True)
        return Path(re.search(r"(?m)^\s*Filename\s+(\S+)", info).group(1))

    lame = plugin_path("lamemp3enc")
    metadata = plugin_path("rtponvifmetadatapay")
    plugins = config.parent / "plugins"
    plugins.mkdir()
    for source in lame.parent.glob("*.so"):
        if source != lame:
            (plugins / source.name).symlink_to(source)
    env = dict(os.environ, GST_PLUGIN_SYSTEM_PATH_1_0=str(plugins), GST_PLUGIN_PATH_1_0=str(metadata.parent),
               GST_REGISTRY_1_0=str(config.parent / "registry.bin"))
    process = subprocess.run([binary, str(config)], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, timeout=15)
    assert process.returncode != 0, process.stdout
    assert "Audio backchannel channel Channel2 (file) requires GStreamer element lamemp3enc" in process.stdout, process.stdout
    print("PASS startup reports the channel and unavailable capture plugin", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="build/main")
    parser.add_argument("--speaker", action="store_true", help="Also send audio to the host default playback device")
    parser.add_argument("--session-timeout", action="store_true", help="Also wait for RTSP session expiry")
    parser.add_argument("--contract", type=Path, help="Prepared pinned ONVIF 26.06 schema cache")
    args = parser.parse_args()
    if args.contract:
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_service_schema
        for name, version in (("media", 10), ("media2", 20)):
            SCHEMAS[name] = load_service_schema(args.contract, f"wsdl/ver{version}/media/wsdl/media.wsdl", "26.06")
    with tempfile.TemporaryDirectory(prefix="osrv-backchannel-") as tmp:
        config, captures = configure(Path(tmp), args.speaker)
        binary = str(Path(args.binary).resolve())
        verify_startup_failure(config, binary)
        run(config, captures, binary, args.speaker, args.session_timeout)


if __name__ == "__main__":
    main()
