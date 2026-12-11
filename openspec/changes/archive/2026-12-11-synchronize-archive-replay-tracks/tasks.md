# Tasks

## 1. Packet-level regression

- [x] 1.1 Extend the interleaved replay reader in `unit_tests/recording_storage_smoke.py` to retain RTP and compound RTCP in receive order. Decode the archive NTP timestamp, sequence, and marker from RTP and identify BYE by SSRC. Verify the parser with JPEG fragments, PCMU, and a compound SR/SDES/BYE packet.
- [x] 1.2 Use a copied archive fixture with JPEG and PCMU and a finite advertised span. Add an aggregate `Rate-Control: no` replay test that proves the current implementation fails archive-time ordering or emits BYE before the final video access unit. Compute expected terminal media positions independently from the fixture and negotiated range.

## 2. Archive ordering and completion

- [x] 2.1 Stage stamped RTP in bounded per-track queues and merge by archive timestamp for the negotiated, available tracks. Add focused tests for unequal producer speeds, equal timestamps, JPEG fragments, sparse metadata, and a video-only SETUP.
- [x] 2.2 Route the merged output through ordered transport submission. Coordinate normal branch EOS and any resulting BYE with the final RTP delivery. Verify task 1.2 passes, including complete video and audio through the configured end and no early BYE. Verify unpaced RTCP sender reports retain zero RTP/NTP timestamps and check the archive-boundary E flag separately.
- [x] 2.3 Preserve transport-limited delivery and paced replay behavior. Extend the smoke checks to cover paced TCP, unpaced UDP sender ordering, and existing single-track playback. Describe coordination and finite-span simulation behavior in `docs/architecture.md`.

## 3. PLAY lifecycle

- [x] 3.1 Wire coordinator activation and invalidation into PLAY and seek handling. Exercise successful Immediate repositioning, replacement CSeq and discontinuity flags, invalid Range continuity, and queued old media with a slow TCP reader.
- [x] 3.2 Release blocked publishers and pending output on pause, teardown, disconnect, and shutdown. Test cancellation under backpressure and verify an independent session continues to deliver media.

## 4. Integration verification

- [x] 4.1 Use the documented WSL development build and run CTest, `unit_tests/recording_storage_smoke.py`, and `unit_tests/network_smoke.py` against the locally built server with a copied configuration. Record the commands, results, and environment limits.
- [x] 4.2 Replay the captured scenario from the VMS when available. Compare the new TCP capture by RTP channel, SSRC, and `0xABAC` NTP time. Confirm video reaches the selected range end and normal BYE, if emitted, follows both tracks. Record VMS availability and any unverified client behavior.

### Validation

The WSL Docker `default` context used Debian 13 and GStreamer 1.26.2. The local
`osrv-dev:latest` image lacked Pango development headers. The build used the
local Trixie development image `osrv-device-io-dev:local` and the recording
smoke used the same binary in `osrv-time-overlay-validation:local` for Tesseract
with English data. The smoke servers ran in isolated Docker network namespaces
with disposable configuration copies.

| Command | Result |
| --- | --- |
| `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON` | Configured the source build |
| `cmake --build build --parallel 2` | Built the emulator and test executable |
| `ctest --test-dir build --output-on-failure` | Passed 1/1 CTest suites |
| `python3 -u unit_tests/recording_storage_smoke.py --binary build/main --contract /contract` | Passed the recording, search, replay, and cancellation scenarios using the pinned ONVIF 26.06 cache |
| `python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface 127.0.0.1` | Passed loopback unicast and multicast discovery and live TCP and UDP RTP |

The unpaced TCP fixture reproduced a roughly 3.65-second backward archive-time
jump on the baseline. The new build delivered 90 JPEG frames and 48,000 PCMU
samples over six seconds of archive time in `0xABAC` order across both RTP
channels. The RTCP BYE SSRCs matched those channels and both BYEs followed the
terminal RTP. The check also passed through HTTP and HTTPS RTSP tunnels.

The original VMS capture and client were unavailable. The comparison used the
synthetic wire trace. Windows/LAN behavior and completion in that VMS remain
unverified.
