#!/usr/bin/env python3
"""Verify live audio SOAP, RTP packing, scoped renewal and the admin API."""

import argparse
from contextlib import ExitStack
import http.client
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time

from https_smoke import values
from network_smoke import Rtsp, udp_pair
from rtsp_backchannel_smoke import TT, clone_channel, stream_path
from rtsp_http_smoke import CONTEXT, ROOT, SCHEMAS, TunnelSocket, soap

MAIN = "ProfileToken0"
SHARED = "SharedAudio"
SECOND = "ProfileToken0_1"
VIDEO_ONLY = "ProfileToken0_2"
SOURCE = "AudioSrcCfg0"
PCMU = "AudioEncCfg0"
PCMA = "AudioEnc_PCMA_Channel0"
RFC = "AudioEnc_G726_Channel0"
AAL2 = "AudioEnc_G726-AAL2_Channel0"


def configure(path, metadata):
    shutil.copytree(ROOT / "server_configs", path)
    common = path / "common.config"
    settings = json.loads(common.read_text())
    settings.update(authentication="none", rtsp_metadata={"enabled": metadata})
    common.write_text(json.dumps(settings))
    topology_path = path / "channels.config"
    topology = json.loads(topology_path.read_text())
    channel = topology["channels"][0]
    topology["channels"] += [clone_channel(channel, i) for i in (1, 2)]
    for item in topology["channels"]:
        item["audioOutput"] = {"mode": "disabled"}
        for label in ("AudioOutput", "AudioDecoder"):
            item["media"].pop(label, None)
            for profile in item["media"]["MediaProfiles"]:
                profile.pop(label, None)
    catalog = channel["media"]
    catalog["MediaProfiles"].append({
        "token": SHARED, "Name": "Audio-only sibling", "fixed": False,
        "AudioSource": "OtherSource", "AudioEncoder": PCMU,
    })
    catalog["AudioSources"].append({"Token": "OtherInput"})
    catalog["AudioSource"].append({"token": "OtherSource", "Name": "Other source",
                                   "UseCount": "0", "SourceToken": "OtherInput"})
    video_only = topology["channels"][2]["media"]
    for typ in ("AudioSource", "AudioEncoder", "AudioSources"):
        video_only[typ] = []
        for profile in video_only["MediaProfiles"]:
            profile.pop(typ, None)
    if metadata:
        catalog["MediaProfiles"][0]["Metadata"] = catalog["Metadata"][0]["token"]
    else:
        for item in topology["channels"]:
            for profile in item["media"]["MediaProfiles"]:
                profile.pop("Metadata", None)
    topology_path.write_text(json.dumps(topology))


def call(service, operation, body="", expected=200):
    return soap("http", 8080, service, operation, body, expected=expected)


def element(name, value):
    return f"<t:{name}>{value}</t:{name}>"


def set_encoder(service, token, encoding, bitrate, name="Live test encoder", expected=200, force=True):
    multicast = ("<tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type>"
                 "<tt:IPv4Address>0.0.0.0</tt:IPv4Address></tt:Address>"
                 "<tt:Port>0</tt:Port><tt:TTL>1</tt:TTL><tt:AutoStart>false</tt:AutoStart>"
                 "</tt:Multicast><tt:SessionTimeout>PT60S</tt:SessionTimeout>")
    fields = (f"<tt:Name>{name}</tt:Name><tt:UseCount>999</tt:UseCount>"
              f"<tt:Encoding>{encoding}</tt:Encoding><tt:Bitrate>{bitrate}</tt:Bitrate>"
              "<tt:SampleRate>8</tt:SampleRate>")
    body = f'<t:Configuration xmlns:tt="{TT}" token="{token}">{fields}'
    body += (multicast if service == "media" else "") + "</t:Configuration>"
    if service == "media" and force:
        body += "<t:ForcePersistence>false</t:ForcePersistence>"
    return call(service, "SetAudioEncoderConfiguration", body, expected)


def attach(service, profile, token, expected=200):
    body = element("ProfileToken", profile)
    if service == "media2":
        body += f"<t:Configuration><t:Type>AudioEncoder</t:Type>{element('Token', token)}</t:Configuration>"
        return call(service, "AddConfiguration", body, expected)
    return call(service, "AddAudioEncoderConfiguration", body + element("ConfigurationToken", token), expected)


def set_source(service, target, expected=200):
    body = (f'<t:Configuration xmlns:tt="{TT}" token="{SOURCE}"><tt:Name>Selected input</tt:Name>'
            f"<tt:UseCount>999</tt:UseCount><tt:SourceToken>{target}</tt:SourceToken></t:Configuration>")
    if service == "media":
        body += "<t:ForcePersistence>0</t:ForcePersistence>"
    return call(service, "SetAudioSourceConfiguration", body, expected)


def profile_encoder(service, profile):
    if service == "media":
        response = call(service, "GetProfile", element("ProfileToken", profile))
        return response.find(f".//{{{TT}}}AudioEncoderConfiguration")
    response = call(service, "GetProfiles", element("Token", profile) + element("Type", "AudioEncoder"))
    return response.find(".//{http://www.onvif.org/ver20/media/wsdl}AudioEncoder")


class Stream:
    def __init__(self, path, transport="tcp", client=None):
        self.socket = None
        self.udp = transport == "udp"
        port = {"http": 8080, "https": 8443}.get(transport, 8554)
        self.uri = f"rtsp://127.0.0.1:{port}{path}"
        if transport in ("http", "https"):
            self.client = Rtsp.__new__(Rtsp)
            self.client.socket = TunnelSocket(transport, port, path)
            self.client.buffer, self.client.sequence = b"", 0
        else:
            self.client = client or Rtsp("127.0.0.1", port)
        self.owns_client = client is None
        self.session = None

    def close(self):
        if self.owns_client:
            self.client.socket.close()
        if self.socket:
            for connection in self.socket:
                connection.close()

    def describe(self):
        _, sdp = self.client.request("DESCRIBE", self.uri, "Accept: application/sdp\r\n")
        sections = re.split(r"(?m)^m=", sdp.decode())[1:]
        video = next((part for part in sections if part.startswith("video ")), None)
        self.video_control = re.search(r"(?m)^a=control:([^\r\n]+)", video).group(1) if video else None
        audio = [part for part in sections if part.startswith("audio ")]
        if not audio:
            return None, sections
        assert len(audio) == 1, sdp
        self.control = re.search(r"(?m)^a=control:([^\r\n]+)", audio[0]).group(1)
        self.payload = int(audio[0].splitlines()[0].split()[3])
        mapping = re.search(rf"(?m)^a=rtpmap:{self.payload} ([^\r\n]+)", audio[0]).group(1)
        assert not any(str(self.payload) in part.splitlines()[0].split()[3:] for part in sections if part != audio[0])
        return mapping, sections

    def setup(self, channel=0, expected=200):
        if self.udp:
            self.socket, port = udp_pair()
            transport = f"RTP/AVP;unicast;client_port={port}-{port + 1}"
        else:
            transport = f"RTP/AVP/TCP;unicast;interleaved={channel}-{channel + 1}"
        head, _ = self.client.request("SETUP", f"{self.uri}/{self.control}",
                                      f"Transport: {transport}\r\n", expected)
        if expected == 200:
            self.session = re.search(r"Session:\s*([^;\r\n]+)", head, re.I).group(1)
            if not self.udp:
                self.channel = int(re.search(r"interleaved=(\d+)-", head).group(1))

    def setup_video(self, channel):
        head, _ = self.client.request("SETUP", f"{self.uri}/{self.video_control}",
            f"Transport: RTP/AVP/TCP;unicast;interleaved={channel}-{channel + 1}\r\nSession: {self.session}\r\n")
        return int(re.search(r"interleaved=(\d+)-", head).group(1))

    def play(self, expected=200):
        reply, _ = self.client.request("PLAY", self.uri, f"Session: {self.session}\r\n", expected)
        assert f"CSeq: {self.client.sequence}\r\n" in reply + "\r\n", reply

    def packet(self):
        if self.udp:
            data = self.socket[0].recv(65536)
        else:
            while True:
                channel, data = self.client.interleaved()
                if channel == self.channel:
                    break
        assert data[0] == 0x80 and data[1] & 127 == self.payload, data[:12]
        return int.from_bytes(data[4:8], "big"), data[12:]


def tone(token):
    result = 2166136261
    for byte in token.encode():
        result = ((result ^ byte) * 16777619) & 0xFFFFFFFF
    return 300 + result % 1100


def check_samples(stream, encoding, bitrate, token):
    code_size = bitrate // 8
    encoded = bytearray()
    last = None
    samples = 0
    while samples < 3500:
        timestamp, packet = stream.packet()
        if last is not None:
            assert (timestamp - last) & 0xFFFFFFFF == length, (timestamp, last, length)
        assert len(packet) * 8 % code_size == 0
        length = len(packet) * 8 // code_size
        last = timestamp
        samples += length
        encoded.extend(packet)
    if encoding in ("PCMU", "PCMA"):
        input_format = ["-f", "mulaw" if encoding == "PCMU" else "alaw", "-ar", "8000", "-ac", "1"]
    else:
        input_format = ["-f", "g726" if encoding.startswith("AAL2-") else "g726le", "-code_size", str(code_size)]
    decoded = subprocess.run(["ffmpeg", "-v", "error", *input_format, "-i", "pipe:0",
                              "-f", "s16le", "pipe:1"], input=encoded, stdout=subprocess.PIPE, check=True).stdout
    assert len(decoded) == 2 * samples
    signal = struct.unpack(f"<{samples}h", decoded)[700:3300]
    hz = tone(token)
    cosine = sum(value * math.cos(2 * math.pi * hz * i / 8000) for i, value in enumerate(signal))
    sine = sum(value * math.sin(2 * math.pi * hz * i / 8000) for i, value in enumerate(signal))
    fraction = 2 * (cosine**2 + sine**2) / (len(signal) * sum(value * value for value in signal))
    assert fraction > .72, (encoding, token, hz, fraction)


def contract_and_modes():
    main_path = stream_path("media", MAIN, "tcp")
    shared_path = stream_path("media2", SHARED, "tcp")
    assert main_path == stream_path("media2", MAIN, "tcp")
    assert "ter:NoConfig" in values(call("media", "GetAudioEncoderConfiguration",
                                        element("ConfigurationToken", "Unknown"), 400), "Value")
    assert "ter:NoProfile" in values(call("media2", "GetAudioSourceConfigurationOptions",
                                         element("ProfileToken", "Unknown"), 400), "Value")
    for service in ("media", "media2"):
        generic = call(service, "GetAudioEncoderConfigurationOptions")
        assert set(values(generic, "Items")) == {"8", "16", "24", "32", "40", "64"}
        exact_source = call(service, "GetAudioSourceConfigurationOptions", element("ConfigurationToken", SOURCE))
        assert set(values(exact_source, "InputTokensAvailable")) == {"AudioSource0", "OtherInput"}
    candidates = call("media", "GetCompatibleAudioEncoderConfigurations", element("ProfileToken", MAIN))
    assert set(values(candidates, "Encoding")) == {"G711", "G726"}
    assert set(values(call("media2", "GetAudioEncoderConfigurations", element("ProfileToken", MAIN)),
                      "Encoding")) == {"PCMU", "PCMA", "G726"}
    for service in ("media", "media2"):
        options = call(service, "GetAudioSourceConfigurationOptions", element("ProfileToken", MAIN))
        assert set(values(options, "InputTokensAvailable")) == {"AudioSource0", "OtherInput"}
        exact = element("ConfigurationToken", AAL2)
        options = call(service, "GetAudioEncoderConfigurationOptions", exact + element("ProfileToken", MAIN))
        assert set(values(options, "Items")) == {"16", "24", "32", "40", "8"}
        assert values(options, "Encoding") == ["G726"]
    assert values(call("media2", "GetAudioEncoderConfigurations", element("ProfileToken", VIDEO_ONLY)), "Encoding") == []
    assert "ter:IncompatibleConfiguration" in values(call("media2", "GetAudioEncoderConfigurationOptions",
            element("ConfigurationToken", RFC) + element("ProfileToken", SECOND), 400), "Value")
    assert "ter:ConfigurationConflict" in values(attach("media", SECOND, RFC, 400), "Value")
    assert "ter:ConfigModify" in values(set_encoder("media", AAL2, "G726", 48, expected=400), "Value")
    assert "ter:ConfigModify" in values(set_encoder("media", AAL2, "G726", 32, expected=400, force=False), "Value")
    assert "ter:ConfigModify" in values(set_encoder("media2", RFC, "PCMU", 64, expected=400), "Value")
    assert "ter:ConfigModify" in values(set_source("media2", "AudioSource0_1", 400), "Value")
    for token, name, rates in ((PCMU, "PCMU", (64,)), (PCMA, "PCMA", (64,)),
                               (RFC, "G726", (16, 24, 32, 40)), (AAL2, "AAL2-G726", (16, 24, 32, 40))):
        attach("media" if token in (PCMU, RFC) else "media2", MAIN, token)
        for bitrate in rates:
            encoding = f"{name}-{bitrate}" if name.endswith("G726") else name
            service = "media" if bitrate in (16, 32) else "media2"
            encoding_value = "G726" if name.endswith("G726") else "G711" if service == "media" else name
            set_encoder(service, token, encoding_value, bitrate)
            for read_service in ("media", "media2"):
                config = profile_encoder(read_service, MAIN)
                assert config.get("token") == token
                assert values(config, "UseCount") == (["2"] if token == PCMU else ["1"])
                assert values(config, "Bitrate") == [str(bitrate)]
                assert values(config, "Encoding") == ["G726" if name.endswith("G726")
                                                      else "G711" if read_service == "media" else name]
            stream = Stream(main_path)
            try:
                assert stream.describe()[0] in (f"{encoding}/8000", f"{encoding}/8000/1")
                assert stream.payload == {"PCMU": 0, "PCMA": 8}.get(encoding, 97)
                stream.setup()
                stream.play()
                check_samples(stream, encoding, bitrate, "AudioSource0")
            finally:
                stream.close()
            print(f"PASS {encoding} SDP, timestamps and FFmpeg decode", flush=True)
    assert profile_encoder("media2", SHARED).get("token") == PCMU
    set_source("media", "OtherInput")
    source = call("media2", "GetAudioSourceConfigurations", element("ConfigurationToken", SOURCE))
    assert values(source, "SourceToken") == ["OtherInput"]
    assert values(source, "UseCount") == ["1"]
    set_source("media2", "AudioSource0")
    source = call("media", "GetAudioSourceConfiguration", element("ConfigurationToken", SOURCE))
    assert values(source, "SourceToken") == ["AudioSource0"]
    set_source("media2", "OtherInput")
    stream = Stream(main_path, "udp")
    try:
        assert stream.describe()[0] == "AAL2-G726-40/8000"
        stream.setup()
        stream.play()
        check_samples(stream, "AAL2-G726-40", 40, "OtherInput")
    finally:
        stream.close()
    sibling = Stream(shared_path)
    other = Stream(stream_path("media2", SECOND, "tcp"))
    silent = Stream(stream_path("media2", VIDEO_ONLY, "tcp"))
    try:
        assert len(sibling.describe()[1]) == 1
        assert silent.describe()[0] is None
        sibling.setup()
        sibling.play()
        check_samples(sibling, "PCMU", 64, "OtherInput")
        other.describe()
        other.setup()
        other.play()
        check_samples(other, "PCMU", 64, "AudioSource0_1")
    finally:
        sibling.close()
        other.close()
        silent.close()
    print("PASS cross-service readback, scoped options, audio-only and video-only, second input and channel", flush=True)


def renewal():
    attach("media2", SHARED, AAL2)
    main_path = stream_path("media2", MAIN, "tcp")
    shared_path = stream_path("media2", SHARED, "tcp")
    other_path = stream_path("media2", SECOND, "tcp")
    with ExitStack() as stack:
        client = Rtsp("127.0.0.1", 8554)
        stack.callback(client.socket.close)
        main, sibling, other = (Stream(path, client=client) for path in (main_path, shared_path, other_path))
        video_channels = []
        for index, stream in enumerate((main, sibling, other)):
            stream.describe()
            stream.setup(index * 2)
            if stream.video_control:
                video_channels.append(stream.setup_video(6 + index * 2))
            stream.play()
        assert len(video_channels) == 2
        udp = Stream(main_path, "udp")
        stack.callback(udp.close)
        udp.describe()
        udp.setup()
        udp.play()
        udp.packet()
        waiting = Stream(main_path)
        stack.callback(waiting.close)
        waiting.describe()
        set_encoder("media2", AAL2, "G726", 40, name="Renamed while playing")
        for stream in (main, sibling, other):
            stream.play()
            stream.packet()
        set_encoder("media2", AAL2, "G726", 24)
        goodbye_channels = {main.channel + 1, sibling.channel + 1, video_channels[0] + 1}
        while goodbye_channels:
            channel, packet = client.interleaved()
            if channel not in goodbye_channels:
                continue
            offset = 0
            while offset + 4 <= len(packet):
                size = (int.from_bytes(packet[offset + 2:offset + 4], "big") + 1) * 4
                if packet[offset + 1] == 203:
                    goodbye_channels.remove(channel)
                    break
                offset += size
        udp.play(expected=454)
        waiting.setup(expected=455)
        for stream in (main, sibling):
            stream.play(expected=454)
        other.play()
        while True:
            channel, packet = client.interleaved()
            if channel == video_channels[1]:
                assert packet[1] & 127 == 96
                break
        other.packet()
        fresh = Stream(main_path, client=client)
        assert fresh.describe()[0] == "AAL2-G726-24/8000"
        fresh.setup(0)
        assert fresh.channel == 0
        fresh.play()
        check_samples(fresh, "AAL2-G726-24", 24, "OtherInput")
        other.packet()
        fresh_udp = Stream(main_path, "udp")
        stack.callback(fresh_udp.close)
        assert fresh_udp.describe()[0] == "AAL2-G726-24/8000"
        fresh_udp.setup()
        fresh_udp.play()
        check_samples(fresh_udp, "AAL2-G726-24", 24, "OtherInput")
        attach("media", MAIN, RFC)
        fresh.play(expected=454)
        fresh_udp.play(expected=454)
        assert profile_encoder("media2", MAIN).get("token") == RFC
        assert profile_encoder("media", SHARED).get("token") == AAL2
        switched = Stream(main_path, client=client)
        assert switched.describe()[0] == "G726-40/8000"
        switched.setup(0)
        switched.play()
        check_samples(switched, "G726-40", 40, "OtherInput")
        attach("media2", MAIN, AAL2)
        switched.play(expected=454)
        assert profile_encoder("media", MAIN).get("token") == AAL2
        other.play()
    print("PASS shared renewal, RTCP BYE, stale SETUP, TCP/UDP reconnect and both SOAP attachment paths", flush=True)


def admin_api(config):
    connection = http.client.HTTPConnection("127.0.0.1", 8080, timeout=15)

    def request(method, path, body=None, cookie="", marker="live-audio"):
        headers = {"Cookie": cookie, "X-ONVIF-Admin": marker, "Content-Type": "application/json"}
        connection.request(method, path, json.dumps(body) if body is not None else None, headers)
        response = connection.getresponse()
        return response.status, response.getheader("Set-Cookie"), response.read()

    route = "/admin/api/live-audio"
    assert request("GET", route)[0] == 401
    assert request("POST", route, {})[0] == 401
    user = next(user for user in json.loads((config / "users.config").read_text())["users"]
                if user["type"] == "administrator" and str(user["enabled"]).lower() == "true")
    status, cookie, _ = request("POST", "/admin/api/login",
                                {"login": user["login"], "password": user["password"]}, marker="login")
    assert status == 200
    cookie = cookie.split(";", 1)[0]
    status, _, page = request("GET", "/admin/channels", cookie=cookie)
    assert status == 200 and b'id="live-audio-profiles"' in page and b'href="/admin/channels" aria-current="page"' in page
    topology = config / "channels.config"
    saved = json.loads(topology.read_text())
    saved["channels"][0]["name"] = "Pending name"
    topology.write_text(json.dumps(saved))
    status, _, body = request("GET", route, cookie=cookie)
    assert status == 200
    active = json.loads(body)
    command = {"revision": active["revision"], "profile": MAIN, "encoder": RFC, "bitrate": 24}
    status, _, reply = request("POST", route, dict(command, bitrate=48), cookie)
    assert status == 400, reply
    set_encoder("media", AAL2, "G726", 24, name="SOAP revision")
    status, _, body = request("POST", route, command, cookie)
    assert status == 409, body
    latest = json.loads(request("GET", route, cookie=cookie)[2])
    assert next(item["name"] for item in latest["encoders"] if item["token"] == AAL2) == "SOAP revision"
    command["revision"] = latest["revision"]
    status, _, body = request("POST", route, command, cookie)
    assert status == 200, body
    assert profile_encoder("media", MAIN).get("token") == RFC
    assert profile_encoder("media2", SHARED).get("token") == AAL2
    assert json.loads(topology.read_text())["channels"][0]["name"] == "Pending name"

    if os.geteuid() != 0:
        revision = json.loads(body)["audio"]["revision"]
        before = topology.read_bytes()
        mode = config.stat().st_mode
        config.chmod(0o555)
        try:
            status, _, reply = request("POST", route, dict(command, revision=revision, bitrate=32), cookie)
            assert status == 507, reply
        finally:
            config.chmod(mode)
        assert topology.read_bytes() == before
        assert values(profile_encoder("media2", MAIN), "Bitrate") == ["24"]
        print("PASS failed atomic write preserved the active and saved audio", flush=True)
    for transport in ("http", "https"):
        stream = Stream(stream_path("media2", MAIN, transport, CONTEXT), transport)
        try:
            assert stream.describe()[0] == "G726-24/8000"
            stream.setup()
            stream.play()
            check_samples(stream, "G726-24", 24, "OtherInput")
        finally:
            stream.close()
    connection.close()
    print("PASS admin authorization, stale and invalid writes, pending topology and HTTP/HTTPS RTP", flush=True)


def browser_ui(config):
    from admin_session import browser_login, navigate_sidebar
    from selenium import webdriver
    from selenium.webdriver.chrome.service import Service
    from selenium.webdriver.common.by import By
    from selenium.webdriver.support.ui import Select, WebDriverWait

    attach("media2", SHARED, AAL2)
    options = webdriver.ChromeOptions()
    for flag in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--window-size=1440,1000"):
        options.add_argument(flag)
    with webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options) as browser:
        wait = WebDriverWait(browser, 20)
        browser.execute_cdp_cmd("Emulation.setEmulatedMedia", {
            "features": [{"name": "prefers-reduced-motion", "value": "reduce"}]})
        browser_login(browser)
        navigate_sidebar(browser, "channels")
        wait.until(lambda driver: driver.current_url.endswith("/admin/channels"))
        assert browser.find_element(By.CSS_SELECTOR, "a[aria-current=page]").get_attribute("href").endswith("/admin/channels")
        main = "//*[@id='live-audio-profiles']/fieldset[legend[contains(text(), 'Main stream')]]"
        row = lambda: browser.find_element(By.XPATH, main)
        wait.until(lambda driver: driver.find_element(By.XPATH, main))
        channel = "details[data-channel='Channel0']"
        summary = wait.until(lambda driver: driver.find_element(By.CSS_SELECTOR, f"{channel} summary"))
        browser.execute_script("arguments[0].scrollIntoView({block: 'center'})", summary)
        summary.click()
        name = browser.find_element(By.CSS_SELECTOR, f"{channel} > label > input")
        name.clear()
        name.send_keys("Pending browser topology")

        encoder, bitrate = row().find_elements(By.TAG_NAME, "select")
        Select(encoder).select_by_value(AAL2)
        assert bitrate.get_property("value") == "32"
        Select(bitrate).select_by_value("24")
        assert "Audio-only sibling" in row().text
        set_encoder("media2", AAL2, "G726", 32, name="Concurrent SOAP update")
        row().find_element(By.TAG_NAME, "button").click()
        status = browser.find_element(By.ID, "live-audio-message")
        wait.until(lambda _: "changed" in status.text)
        assert encoder.get_property("value") == AAL2 and bitrate.get_property("value") == "24"
        assert name.get_property("value") == "Pending browser topology"

        browser.find_element(By.ID, "live-audio-refresh").click()
        wait.until(lambda _: not status.is_displayed())
        encoder, bitrate = row().find_elements(By.TAG_NAME, "select")
        assert encoder.get_property("value") == AAL2 and bitrate.get_property("value") == "24"
        row().find_element(By.TAG_NAME, "button").click()
        wait.until(lambda _: "Live audio saved" in status.text)
        assert name.get_property("value") == "Pending browser topology"
        assert profile_encoder("media", MAIN).get("token") == AAL2
        save_topology = browser.find_element(By.CSS_SELECTOR, "#channels-editor button[type=submit]")
        browser.execute_script("arguments[0].scrollIntoView({block: 'center'})", save_topology)
        save_topology.click()
        wait.until(lambda driver: driver.find_element(By.ID, "configuration-saved-dialog").get_property("open"))
        topology = json.loads((config / "channels.config").read_text())["channels"][0]
        assert topology["name"] == "Pending browser topology"
        assert next(item for item in topology["media"]["AudioEncoder"] if item["token"] == AAL2)["Bitrate"] == "24"
    print("PASS Chromium navigation, shared bitrate feedback, stale selection retention and topology draft save", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, required=True, help="Path to a disposable configuration copy")
    parser.add_argument("--configure", action="store_true", help="Create fixtures before launching the server")
    parser.add_argument("--metadata-disabled", action="store_true")
    parser.add_argument("--browser", action="store_true", help="Run the Chromium/Selenium editor check")
    parser.add_argument("--contract", type=Path, help="Prepared pinned ONVIF 26.06 schema cache")
    args = parser.parse_args()
    if args.configure:
        configure(args.config, not args.metadata_disabled)
        return
    if args.contract:
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import load_service_schema
        for service, version in (("media", "10"), ("media2", "20")):
            SCHEMAS[service] = load_service_schema(args.contract, f"wsdl/ver{version}/media/wsdl/media.wsdl", "26.06")
    for _ in range(50):
        try:
            call("media2", "GetAudioSourceConfigurations")
            break
        except ConnectionError:
            time.sleep(.1)
    if args.browser:
        browser_ui(args.config)
        return
    contract_and_modes()
    renewal()
    admin_api(args.config)


if __name__ == "__main__":
    main()
