# Tasks

## 1. Reproduce the UDP switch

- [x] 1.1 Extend the recording storage smoke test using a disposable archive with Video, Audio, and Metadata. Obtain the URI for UDP, SETUP Video only, and use the same session and socket pair for both PLAYs. Start with an open clock range at T1, read beyond T1 + 5 seconds, then request T1 + 5 seconds with `Immediate: yes`. Capture the baseline response and identify the failing GStreamer stage from RTSP media and client logs in the documented Docker dev environment. Use the same test to check both PLAY responses, matching RTSP CSeq and Session, RTP-Info, new JPEG frame timing, `0xABAC`, the low CSeq byte, first-packet `D=1`, continued playback, and successful TEARDOWN.

## 2. Implement the archive segment switch

- [x] 2.1 Update archive PLAY handling to validate the clock range against current coverage, force a new flushing seek in the existing media, and bind the selected NTP offset, CSeq and discontinuity to the new segment. Verify the video-only UDP regression passes, including delivery from the new archive time before the initial range would have finished.
- [x] 2.2 Cover immediate PLAY over interleaved TCP with Video, Audio, and Metadata set up. Verify RTP-Info and the first packet of each track against the new segment. Repeat the same range with a different CSeq and exercise a second session to confirm timing and sequence isolation.
- [x] 2.3 Add representative immediate PLAY checks for a bounded range that intersects the next fragment after a gap, and a range with no footage. Verify playback is bounded in the first case and `457 Invalid Range` leaves the old segment and sequence running in the second.
- [x] 2.4 Update `docs/NVR_CHANNELS.md` with the same-session request, observable RTP changes, forward synthetic replay scope, and the smoke-test command. Review the documented exchange against the ONVIF references and automated request sequence.

## 3. Validate integration

- [x] 3.1 Build the source with `ENABLE_UNIT_TESTS=ON` and run `ctest --test-dir build --output-on-failure` in the documented WSL Docker dev workflow. Run `python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /contract` with the pinned schema cache, and run `python3 unit_tests/rtsp_http_smoke.py --binary build/main` for existing tunnel behavior. Run `python3 unit_tests/network_smoke.py` against the source-built server with a disposable configuration and appropriate interface addresses from `BUILD.md`. Record the commands and results.
- [x] 3.2 Verify the same-session UDP replay switch from a native Windows client against the source-built emulator over mirrored WSL networking. Record the result alongside the container checks.

### Validation results

The video-only UDP baseline reproduced `503 Service Unavailable` on CSeq 4
using `GST_DEBUG=rtspmedia:6,rtspclient:6,rtspstream:5`. The first seek and
preroll succeeded. When PLAY unblocked the streams, the audio and metadata
branches reported `not-linked` and put the media in error. The second PLAY's
seek found the media unprepared and the RTSP client returned 503.

The following commands passed in `osrv-dev:latest` on the local WSL Docker Engine.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
ONVIF_DISCOVERY_INTERFACE_IPV4=127.0.0.1 python3 -u unit_tests/recording_storage_smoke.py --binary build/main --contract /contract
ONVIF_DISCOVERY_INTERFACE_IPV4=127.0.0.1 python3 -u unit_tests/rtsp_http_smoke.py --binary build/main
python3 -u unit_tests/network_smoke.py --host 172.17.0.2 --advertised-ip 172.17.0.2 --multicast-interface 172.17.0.2
```

CTest passed 1/1. Recording storage used disposable configuration and the
pinned June 2026 ONVIF schema cache at `/contract`. The tunnel matrix passed
for HTTP and HTTPS with and without metadata. The network test used a
disposable configuration with authentication disabled and the Docker bridge
IPv4 for advertisement, discovery and the client. Unicast and multicast
discovery and live RTP over TCP and UDP passed in that namespace.

On the Windows host, a native Python 3.14 client verified the same video-only
UDP exchange against the source build at the mirrored WSL address
`192.168.0.16`. Both PLAYs returned 200. The switch reused the session and
UDP port pair, and the RTP-Info, archive timestamp, CSeq byte, first-packet
discontinuity and TEARDOWN checks passed.
