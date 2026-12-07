#!/usr/bin/env python3
"""Check SOAP configuration and session timeouts on a local replay server."""
import argparse
from contextlib import ExitStack
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import re
import struct
import sys
import time
from urllib.parse import urlsplit
import xml.etree.ElementTree as ET

from network_smoke import Rtsp, udp_pair
from rtsp_http_smoke import NAMESPACES, SOAP, TunnelSocket, request, setup

TYPES = 'http://www.onvif.org/ver10/schema'
REPLAY = NAMESPACES['replay']


def soap(port, operation, body='', *, default_namespace=False, schema=None, fault_schema=None, expected=200):
    tag = operation if default_namespace else f'r:{operation}'
    ns = f' xmlns="{REPLAY}"' if default_namespace else ''
    xml = (f'<s:Envelope xmlns:s="{SOAP}" xmlns:r="{REPLAY}" xmlns:tt="{TYPES}">'
           f'<s:Body><{tag}{ns}>{body}</{tag}></s:Body></s:Envelope>')
    headers = {'Content-Type': f'application/soap+xml; action="{REPLAY}/{operation}"'}
    status, _, data = request('http', port, '/onvif/replay_service', xml, headers)
    assert status == expected, (status, data)
    if schema and expected == 200:
        from lxml import etree
        for message in (xml.encode(), data):
            schema.validate(etree.tostring(etree.fromstring(message).find(f'{{{SOAP}}}Body')[0]))
    if fault_schema and expected != 200:
        fault_schema.validate(data)
    return ET.fromstring(data).find(f'{{{SOAP}}}Body')[0]


def set_timeout(port, seconds, schema):
    result = soap(port, 'SetReplayConfiguration',
                  f'<r:Configuration><tt:SessionTimeout>PT{seconds}S</tt:SessionTimeout></r:Configuration>',
                  schema=schema)
    assert result.tag == f'{{{REPLAY}}}SetReplayConfigurationResponse' and len(result) == 0


def read_timeout(port, schema, default_namespace=False):
    result = soap(port, 'GetReplayConfiguration', default_namespace=default_namespace, schema=schema)
    return result.findtext(f'{{{REPLAY}}}Configuration/{{{TYPES}}}SessionTimeout')


def track_urls(client, uri):
    _, sdp = client.request('DESCRIBE', uri, 'Accept: application/sdp\r\n')
    tracks = [value.decode().strip() for value in re.findall(rb'^a=control:(.+)\r?$', sdp, re.M)
              if value.strip() != b'*']
    return [track if '://' in track else f'{uri}/{track}' for track in tracks]


def setup_track(client, track, timeout, transport='RTP/AVP/TCP;unicast;interleaved=0-1', session=None):
    headers = f'Transport: {transport}\r\n' + (f'Session: {session}\r\n' if session else '')
    response, _ = client.request('SETUP', track, headers)
    match = re.search(r'^Session:\s*([^;\r\n]+)(?:;\s*timeout=(\d+))?\r?$', response, re.I | re.M)
    assert match and int(match.group(2) or 60) == timeout, response
    assert session is None or session == match.group(1), response
    return match.group(1), response


def expire_check(port, uri, sessions):
    # Use a fresh connection since GStreamer may close the old one during cleanup.
    check = Rtsp('127.0.0.1', port)
    try:
        for session in sessions:
            check.request('GET_PARAMETER', uri, f'Session: {session}\r\n', expected=454)
    finally:
        check.socket.close()


def check_lifetime(stack, port, uri):
    def open_session(transport):
        client = Rtsp('127.0.0.1', port)
        stack.callback(client.socket.close)
        session, response = setup_track(client, track_urls(client, uri)[0], 10, transport)
        return client, session, response

    tcp = 'RTP/AVP/TCP;unicast;interleaved=0-1'
    rtsp, rtsp_session, _ = open_session(tcp)
    _, idle_session, _ = open_session(tcp)
    receivers, client_port = udp_pair()
    for receiver in receivers:
        stack.callback(receiver.close)
    udp, udp_session, response = open_session(f'RTP/AVP;unicast;client_port={client_port}-{client_port + 1}')
    server_ports = re.search(r'server_port=(\d+)-(\d+)', response)
    assert server_ports, response
    server_rtcp = int(server_ports.group(2))
    start = (datetime.now(timezone.utc) - timedelta(minutes=2)).strftime('%Y%m%dT%H%M%SZ')
    udp.request('PLAY', uri, f'Session: {udp_session}\r\nRequire: onvif-replay\r\nRange: clock={start}-\r\n')
    data, _ = receivers[0].recvfrom(65536)
    assert len(data) >= 12 and data[0] >> 6 == 2, data[:12]
    sender_ssrc = struct.unpack_from('!I', data, 8)[0]
    sender = 0x12345678
    # One receiver report block and a CNAME, sent from the negotiated RTCP port.
    report = struct.pack('!BBHIIIIIII', 0x81, 201, 7, sender, sender_ssrc, 0, 0, 0, 0, 0)
    cname = struct.pack('!BBHI', 0x81, 202, 3, sender) + b'\x01\x05smoke\x00'
    time.sleep(8)
    rtsp.request('GET_PARAMETER', uri, f'Session: {rtsp_session}\r\n')
    receivers[1].sendto(report + cname, ('127.0.0.1', server_rtcp))
    # The unrenewed session must have reached its timeout plus a five-second cleanup tick.
    time.sleep(8)
    expire_check(port, uri, [idle_session])
    udp.request('GET_PARAMETER', uri, f'Session: {udp_session}\r\n')
    rtsp.request('GET_PARAMETER', uri, f'Session: {rtsp_session}\r\n')
    time.sleep(16)
    expire_check(port, uri, [udp_session, rtsp_session])
    print('PASS RTSP and unicast RTCP renewal, idle cleanup and RTSP 454')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', type=Path, required=True, help='Running server configuration copy with a populated archive')
    parser.add_argument('--http-port', type=int, default=8080)
    parser.add_argument('--rtsp-port', type=int, default=8554)
    parser.add_argument('--contract', type=Path, help='Prepared pinned ONVIF 26.06 schema cache')
    args = parser.parse_args()
    schema = fault_schema = None
    if args.contract:
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'experiments/rtsp_metadata'))
        from contract import checked_imports, load_service_schema
        from xmlschema import XMLSchema11
        schema = load_service_schema(args.contract, 'wsdl/ver10/replay.wsdl', '26.06')
        imports = checked_imports(args.contract)
        fault_schema = XMLSchema11(str(imports['https://www.w3.org/2003/05/soap-envelope']),
                                   uri_mapper={url: str(path) for url, path in imports.items()},
                                   allow='local', use_fallback=False)

    assert read_timeout(args.http_port, schema, default_namespace=True) == 'PT60S'
    archive = json.loads((args.config / 'recording_archive.json').read_text())
    recordings = archive['recordings']
    token = next(iter(recordings.values() if isinstance(recordings, dict) else recordings))['token']
    setup_xml = setup('RTSP').replace('t:StreamSetup', 'r:StreamSetup')
    result = soap(args.http_port, 'GetReplayUri', setup_xml + f'<r:RecordingToken>{token}</r:RecordingToken>',
                  schema=schema)
    uri = result.findtext(f'{{{REPLAY}}}Uri')
    path = urlsplit(uri).path
    assert path == f'/onvif/replay/{token}', uri

    with ExitStack() as stack:
        old = Rtsp('127.0.0.1', args.rtsp_port)
        stack.callback(old.socket.close)
        tracks = track_urls(old, uri)
        assert len(tracks) >= 2, tracks
        old_session, _ = setup_track(old, tracks[0], 60)

        set_timeout(args.http_port, 10, schema)
        assert read_timeout(args.http_port, schema) == 'PT10S'
        fault = soap(args.http_port, 'SetReplayConfiguration',
                     '<r:Configuration><tt:SessionTimeout>PT9S</tt:SessionTimeout></r:Configuration>',
                     expected=400, fault_schema=fault_schema)
        assert [node.text for node in fault.iter(f'{{{SOAP}}}Value')] == [
            's:Sender', 'ter:InvalidArgVal', 'ter:ConfigModify']
        assert read_timeout(args.http_port, schema) == 'PT10S'
        setup_track(old, tracks[1], 60, 'RTP/AVP/TCP;unicast;interleaved=2-3', old_session)
        old.request('TEARDOWN', uri, f'Session: {old_session}\r\n')

        live = Rtsp('127.0.0.1', args.rtsp_port)
        stack.callback(live.socket.close)
        live_uri = f'rtsp://127.0.0.1:{args.rtsp_port}/Live&HighStream'
        live_session, _ = setup_track(live, track_urls(live, live_uri)[0], 60)
        live.request('TEARDOWN', live_uri, f'Session: {live_session}\r\n')

        tunnel = Rtsp.__new__(Rtsp)
        tunnel.socket = TunnelSocket('http', args.http_port, path)
        stack.callback(tunnel.socket.close)
        tunnel.buffer, tunnel.sequence = b'', 0
        tunnel_uri = f'rtsp://127.0.0.1:{args.http_port}{path}'
        session, _ = setup_track(tunnel, track_urls(tunnel, tunnel_uri)[0], 10)
        tunnel.request('TEARDOWN', tunnel_uri, f'Session: {session}\r\n')
        print('PASS first SETUP, subsequent track, tunnel and live session timeout')
        check_lifetime(stack, args.rtsp_port, uri)

    if schema:
        print('PASS Replay SOAP requests and responses against the pinned WSDL and imports')


if __name__ == '__main__':
    main()
