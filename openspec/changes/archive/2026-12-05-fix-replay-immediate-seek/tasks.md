# Tasks

## 1. Immediate PLAY with rate control disabled

- [x] 1.1 Extend the PLAY helper in `unit_tests/recording_storage_smoke.py` to send and check `Rate-Control: no`. Add a disposable archive scenario that negotiates only Video over UDP, passes the target during an ongoing PLAY and sends a second PLAY with the same mode and `Immediate: yes`. Confirm that the current implementation returns `551` for the replacement while the first PLAY returns `200 OK`.
- [x] 1.2 Update the archive PLAY hook to allow the forward flushing seek with disabled rate control. Verify that the regression gets `200 OK`, the matching CSeq, the original Session and UDP ports, and `Rate-Control: no`. Verify that the first replacement RTP packet matches RTP-Info, carries the selected archive UTC and low CSeq byte, and sets `D=1`. Verify that subsequent frames advance in the new segment and that the existing default-paced UDP scenario still passes.
- [x] 1.3 Verify disabled pacing with an interleaved receiver that drains RTP through the PLAY exchange. Check negotiated tracks, RTP sampling-time deltas independently of arrival time, and zero RTP and NTP fields in any RTCP Sender Reports. Correct archive sender configuration if the wire behavior differs from the requested mode. Extend the rejected-range check to assert that `457 Invalid Range` preserves the old segment and CSeq in this mode. Run the existing interleaved multi-track, repeat-seek and concurrent-session checks.
- [x] 1.4 Update the replay example and pacing description in `docs/NVR_CHANNELS.md` to cover the supported modes and scope. Verify that the example's headers and described RTP boundary match the smoke assertions.

## 2. Integration validation

- [x] 2.1 Build the emulator and test targets in the documented Docker `dev` environment under WSL. Run `ctest --test-dir build --output-on-failure` and `python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /contract` with the pinned schema bundle.
- [x] 2.2 Run `python3 unit_tests/network_smoke.py` with the documented host, advertised IP and multicast interface arguments against the rebuilt server using a disposable configuration with authentication disabled. Record which discovery and transport checks pass in the selected network environment.
