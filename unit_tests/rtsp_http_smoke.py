#!/usr/bin/env python3
"""Exercise RTSP/RTP over paired HTTP and HTTPS connections using isolated configs."""
import argparse
import base64
import concurrent.futures
from datetime import datetime, timezone
import http.client
import json
from pathlib import Path
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import time
import uuid
import xml.etree.ElementTree as ET
from urllib.parse import urlsplit

from https_smoke import request, values
from network_smoke import Rtsp, jpeg_payload_type, jpeg_rtp

ROOT = Path(__file__).resolve().parents[1]
CONTEXT = ssl._create_unverified_context()  # Only for the isolated development certificate.

SCHEMAS = {}
FAULT_SCHEMA = None
SOAP = 'http://www.w3.org/2003/05/soap-envelope'
NAMESPACES = {'media': 'http://www.onvif.org/ver10/media/wsdl',
              'media2': 'http://www.onvif.org/ver20/media/wsdl',
              'device': 'http://www.onvif.org/ver10/device/wsdl',
              'replay': 'http://www.onvif.org/ver10/replay/wsdl'}


def soap(scheme, port, service, operation, body='', context=None, expected=200):
    payload = (f'<s:Envelope xmlns:s="{SOAP}" xmlns:t="{NAMESPACES[service]}">'
               f'<s:Body><t:{operation}>{body}</t:{operation}></s:Body></s:Envelope>')
    if service in SCHEMAS and expected == 200:
        from lxml import etree
        SCHEMAS[service].validate(etree.tostring(etree.fromstring(payload.encode()).find(f'{{{SOAP}}}Body')[0]))
    status, _, data = request(scheme, port, f'/onvif/{service}_service', payload,
                              {'Content-Type': 'application/soap+xml'}, context)
    assert status == expected, (status, data)
    result = ET.fromstring(data)
    if expected == 200 and service in SCHEMAS:
        SCHEMAS[service].validate(etree.tostring(etree.fromstring(data).find(f'{{{SOAP}}}Body')[0]))
    elif expected != 200 and FAULT_SCHEMA is not None:
        from lxml import etree
        FAULT_SCHEMA.assertValid(etree.fromstring(data))
    return result


class TunnelSocket:
    def __init__(self, scheme, port, path):
        self.sockets = []
        try:
            for _ in range(2):
                stream = socket.create_connection(('127.0.0.1', port), timeout=15)
                if scheme == 'https':
                    stream = CONTEXT.wrap_socket(stream, server_hostname='localhost')
                self.sockets.append(stream)
            self.reader, self.writer = self.sockets
            cookie = uuid.uuid4().hex
            self.reader.sendall((f'GET {path} HTTP/1.0\r\nx-sessioncookie: {cookie}\r\n'
                                 'Accept: application/x-rtsp-tunnelled\r\n\r\n').encode())
            header = b''
            while b'\r\n\r\n' not in header:
                data = self.reader.recv(65536)
                assert data, 'Tunnel GET closed before response'
                header += data
            header, self.pending = header.split(b'\r\n\r\n', 1)
            assert header.startswith(b'HTTP/1.0 200') or header.startswith(b'HTTP/1.1 200'), header
            assert b'application/x-rtsp-tunnelled' in header.lower(), header
            assert b'x-server-ip-address:' not in header.lower(), header
            # Leave the POST body open. Include the first RTSP command in the same write
            # to exercise bytes already read along with the HTTP header.
            self.post = (f'POST {path} HTTP/1.0\r\nx-sessioncookie: {cookie}\r\n'
                         'Content-Type: application/x-rtsp-tunnelled\r\nContent-Length: 32767\r\n\r\n').encode()
        except BaseException:
            self.close()
            raise

    def sendall(self, data):
        encoded = base64.b64encode(data)
        packet, self.post = self.post + encoded, b''
        # Fragment the header and base64 across writes; neither boundary is a message boundary.
        self.writer.sendall(packet[:17])
        self.writer.sendall(packet[17:])

    def recv(self, size):
        if self.pending:
            data, self.pending = self.pending[:size], self.pending[size:]
            return data
        data = self.reader.recv(size)
        assert data, 'Tunnel closed unexpectedly'
        return data

    def close(self):
        for stream in self.sockets:
            stream.close()


def stream(scheme, port, path, metadata, replay_start=None, resolution=(1280, 720), require_audio=True,
           replay_end="", expected_status=200, frame_check=None):
    client = Rtsp.__new__(Rtsp)
    client.socket = TunnelSocket(scheme, port, path)
    client.buffer, client.sequence = b'', 0
    try:
        uri = f'rtsp://127.0.0.1:{port}{path}'
        client.request('OPTIONS', uri)
        _, sdp = client.request('DESCRIBE', uri, 'Accept: application/sdp\r\n')
        assert b'm=video' in sdp and (b'm=audio' in sdp) == require_audio, sdp
        payload_type = jpeg_payload_type(sdp)
        assert (b'm=application' in sdp) == metadata, sdp
        tracks = [track.decode().strip() for track in re.findall(rb'^a=control:(.+)\r?$', sdp, re.M)
                  if track.strip() != b'*']
        session = None
        require = 'Require: onvif-replay\r\n' if replay_start else ''
        for index, track in enumerate(tracks):
            headers = f'Transport: RTP/AVP/TCP;unicast;interleaved={2*index}-{2*index+1}\r\n' + require
            if session:
                headers += f'Session: {session}\r\n'
            response, _ = client.request('SETUP', track if '://' in track else uri + '/' + track, headers)
            session = re.search(r'Session:\s*([^;\r\n]+)', response, re.I).group(1)
        replay_range = f'Range: clock={replay_start}-{replay_end}\r\n' if replay_start else ''
        client.request('PLAY', uri, f'Session: {session}\r\n' + require + replay_range, expected=expected_status)
        if expected_status != 200:
            return
        channels, deadline = set(), time.monotonic() + 20
        expected = set(range(0, 2 * len(tracks), 2))
        frame = []
        while not expected.issubset(channels):
            assert time.monotonic() < deadline, channels
            channel, packet = client.interleaved()
            if channel in expected:
                assert len(packet) >= 12 and packet[0] >> 6 == 2
                if channel == 0:
                    fragment, extension = jpeg_rtp(packet, payload_type, resolution)
                    if replay_start and fragment == 0 and 0 not in channels:
                        assert extension and extension[:2] == b"\xab\xac", extension
                        stamp = int.from_bytes(extension[4:8], "big") - 2208988800
                        stamp += int.from_bytes(extension[8:12], "big") / 2**32
                        start = datetime.strptime(replay_start, '%Y%m%dT%H%M%S.%fZ').replace(tzinfo=timezone.utc)
                        assert start.timestamp() - .02 <= stamp <= start.timestamp() + 1, stamp
                        assert extension[13] == client.sequence & 255, extension
                    if frame_check and 0 not in channels:
                        if fragment == 0:
                            frame = []
                        if fragment == 0 or frame:
                            frame.append(packet)
                        if not frame or not packet[1] & 128:
                            continue
                        frame_check(frame, payload_type)
                channels.add(channel)
        mode = 'replay' if replay_start else 'live'
        print(f'PASS {scheme.upper()} {mode} tunnel: {len(tracks)} RTP tracks, fragmented POST and read-ahead')
    finally:
        client.socket.close()


def setup(protocol):
    return ('<t:StreamSetup xmlns:tt="http://www.onvif.org/ver10/schema"><tt:Stream>RTP-Unicast</tt:Stream>'
            f'<tt:Transport><tt:Protocol>{protocol}</tt:Protocol></tt:Transport></t:StreamSetup>')


def exercise(scheme, port, recording, replay_start, metadata):
    paths = []
    for service in ('media', 'media2'):
        body = '<t:Protocol>RtspOverHttp</t:Protocol>' if service == 'media2' else setup('HTTP')
        result = soap(scheme, port, service, 'GetStreamUri', body + '<t:ProfileToken>ProfileToken0</t:ProfileToken>', context=CONTEXT)
        uri = values(result, 'Uri')[0]
        assert uri.startswith(f'{scheme}://127.0.0.1:{port}/'), uri
        paths.append(urlsplit(uri).path)
        invalid = '<t:Protocol>HTTPS</t:Protocol>' if service == 'media2' else setup('HTTPS')
        fault = soap(scheme, port, service, 'GetStreamUri', invalid + '<t:ProfileToken>ProfileToken0</t:ProfileToken>', context=CONTEXT, expected=400)
        assert 'ter:InvalidStreamSetup' in values(fault, 'Value')
        direct = '<t:Protocol>RTSP</t:Protocol>' if service == 'media2' else setup('RTSP')
        assert values(soap(scheme, port, service, 'GetStreamUri', direct + '<t:ProfileToken>ProfileToken0</t:ProfileToken>', context=CONTEXT), 'Uri')[0].startswith('rtsp://127.0.0.1:8554/')
    assert paths[0] == paths[1], paths
    stream(scheme, port, paths[0], metadata)
    replay_path = f'/onvif/replay/{recording}'
    replay_body = setup('HTTP') + f'<t:RecordingToken>{recording}</t:RecordingToken>'
    replay = soap(scheme, port, 'replay', 'GetReplayUri', replay_body, context=CONTEXT)
    assert values(replay, 'Uri') == [f'{scheme}://127.0.0.1:{port}{replay_path}']
    stream(scheme, port, replay_path, metadata, replay_start=replay_start)
    fault = soap(scheme, port, 'replay', 'GetReplayUri',
                 setup('HTTP') + '<t:RecordingToken>missing</t:RecordingToken>', context=CONTEXT, expected=400)
    assert 'ter:NoRecording' in values(fault, 'Value')
    # Verify normal routes still work after disconnecting an active tunnel.
    soap(scheme, port, 'device', 'GetServices', context=CONTEXT)


def make_recording(scheme, port):
    headers = {"Content-Type": "application/json", "X-ONVIF-Admin": "login"}
    connection = (http.client.HTTPSConnection("127.0.0.1", port, context=CONTEXT, timeout=10)
                  if scheme == "https" else http.client.HTTPConnection("127.0.0.1", port, timeout=10))
    try:
        connection.request("POST", "/admin/api/login", json.dumps({"login": "a", "password": "a1"}), headers)
        response = connection.getresponse()
        assert response.status == 200
        headers["Cookie"] = response.getheader("Set-Cookie").split(";", 1)[0]
        headers["X-ONVIF-Admin"] = "recordings"
        response.read()
        replay_start = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
        for action in ("start", "stop"):
            connection.request("POST", "/admin/api/recordings",
                               json.dumps({"action": action, "channel": "Channel0", "profile": "ProfileToken0"}), headers)
            response = connection.getresponse()
            data = response.read()
            assert response.status == 200, (action, response.status, data)
            if action == "start":
                time.sleep(2)
        connection.request("GET", "/admin/api/recordings", headers=headers)
        response = connection.getresponse()
        assert response.status == 200
        return json.loads(response.read())["jobs"][0]["recording"], replay_start
    finally:
        connection.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', default='build/main')
    parser.add_argument('--network-smoke', action='store_true')
    parser.add_argument('--gstreamer', action='store_true', help='Also test the native rtspsrc HTTP/HTTPS client')
    parser.add_argument('--contract', type=Path, help='Prepared pinned ONVIF 26.06 schema cache')
    args = parser.parse_args()
    binary = str(Path(args.binary).resolve())
    if args.contract:
        global FAULT_SCHEMA
        sys.path.insert(0, str(ROOT / 'experiments/rtsp_metadata'))
        from contract import load_service_schema, load_schema
        for service, path in (('media', 'ver10/media/wsdl/media.wsdl'), ('media2', 'ver20/media/wsdl/media.wsdl'),
                              ('replay', 'ver10/replay.wsdl')):
            SCHEMAS[service] = load_service_schema(args.contract, 'wsdl/' + path, '26.06')
        FAULT_SCHEMA = load_schema(args.contract, resource_faults=True, release='26.06')
    for metadata, http, https in ((True, True, True), (False, True, True), (True, False, True), (True, True, False)):
        with tempfile.TemporaryDirectory(prefix='osrv-tunnel-') as directory:
            config = Path(directory) / 'configs'
            shutil.copytree(ROOT / 'server_configs', config)
            (config / 'recording_archive.json').unlink(missing_ok=True)
            common = json.loads((config / 'common.config').read_text())
            common.update(authentication='none', rtsp_metadata={'enabled': metadata}, http={'enabled': http},
                          https={'enabled': https, 'certificate': '', 'private_key': ''},
                          recording={'initialize_archive': False})
            common['advertised']['ipv4'] = '127.0.0.1'
            (config / 'common.config').write_text(json.dumps(common))
            if not metadata:
                channels = config / 'channels.config'
                topology = json.loads(channels.read_text())
                topology['channels'][0]['media']['MediaProfiles'][0]['Metadata'] = ''
                channels.write_text(json.dumps(topology))
            discovery = json.loads((config / 'discovery.config').read_text())
            discovery['interface_ipv4'] = '127.0.0.1'
            (config / 'discovery.config').write_text(json.dumps(discovery))
            with open(Path(directory) / 'server.log', 'w+') as log:
                process = subprocess.Popen([binary, str(config)], stdout=log, stderr=log)
                try:
                    for _ in range(100):
                        if process.poll() is not None:
                            raise RuntimeError('Server exited during startup')
                        try:
                            with socket.create_connection(('127.0.0.1', 8080 if http else 8443), timeout=.2):
                                break
                        except OSError:
                            time.sleep(.1)
                    print(f'Matrix: metadata={metadata}, HTTP={http}, HTTPS={https}')
                    if metadata:
                        soap('http' if http else 'https', 8080 if http else 8443, 'media',
                             'AddMetadataConfiguration', '<t:ProfileToken>ProfileToken0</t:ProfileToken>'
                             '<t:ConfigurationToken>MetadataToken0</t:ConfigurationToken>', context=CONTEXT)
                    recording, replay_start = make_recording('http' if http else 'https', 8080 if http else 8443)
                    with concurrent.futures.ThreadPoolExecutor() as executor:
                        futures = [executor.submit(exercise, scheme, port, recording, replay_start, metadata)
                                   for scheme, port, enabled in (('http', 8080, http), ('https', 8443, https)) if enabled]
                        for future in futures:
                            future.result()
                    if args.gstreamer and metadata and http and https:
                        for selector, port in (('rtsph', 8080), ('rtspsh', 8443)):
                            subprocess.run(['gst-launch-1.0', '-q', 'rtspsrc',
                                            f'location={selector}://127.0.0.1:{port}/Live&HighStream',
                                            'tls-validation-flags=0', '!', 'application/x-rtp,media=video,encoding-name=JPEG',
                                            '!', 'rtpjpegdepay', '!', 'jpegdec', '!', 'video/x-raw,width=640,height=320',
                                            '!', 'identity', 'eos-after=10', '!', 'fakesink', 'sync=false'],
                                           check=True, timeout=30)
                            print(f'PASS GStreamer rtspsrc {selector}')
                    if args.network_smoke and metadata and http and https:
                        subprocess.run(['python3', str(ROOT / 'unit_tests/network_smoke.py')], check=True, timeout=90)
                except BaseException:
                    log.seek(0)
                    print(log.read()[-16000:])
                    raise
                finally:
                    process.terminate()
                    process.wait(timeout=10)
    print('PASS RTSP HTTP/HTTPS transport matrix')


if __name__ == '__main__':
    main()
