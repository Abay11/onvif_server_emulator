# Tasks

## 1. Automatically created Receivers

- [x] 1.1 Supply the default RTSP target through both Recording job configuration entry points and commit it with the new Receiver and job. Cover the initial mode and URI, source-token readback, replacement by explicit configuration, reference cleanup, and reload of a saved Receiver in the Recording archive and SOAP checks.
- [x] 1.2 Extend `unit_tests/dynamic_recording_smoke.py` for scenario 3-1-12. Activate a job without a separate Receiver configuration, wait for real media and verify Active or PartiallyActive, coverage, priority preemption, and resumption. Verify the default target still works with a different advertised RTSP port.
- [x] 1.3 Document how the initial local URI is selected and persisted, how to replace it, and how pre-existing empty configurations are handled in `docs/NVR_CHANNELS.md`.

## 2. Receiver-backed recording lifecycle

- [x] 2.1 Exercise the five flows from scenarios 2-1-20, 2-1-22, 2-1-23, 2-1-25 and 2-1-27 against a reachable IPv4 RTSP source in `unit_tests/dynamic_recording_smoke.py`. Check start, stop through job Idle, stop through Receiver NeverConnect, deletion, and reconfiguration during recording. Verify state, actual coverage, preservation of earlier attributes, and stale callback rejection.
- [x] 2.2 Accept bracketed IPv6 link-local RTSP URIs with a `%25` zone delimiter and an explicit port, as well as equivalent unbracketed addresses for compatibility. Carry the resolved scope to the RTSP client. Check bracketed URI serialization in `GetReceiver`, `GetReceivers`, and `CreateReceiver` responses and resubmit the returned URI to `ConfigureReceiver`. Assert `BadConfiguration` and preservation of the prior configuration for invalid IPv6 literals, malformed zones and invalid ports. Exercise unresolved local scope as a Receiver connection failure.
- [x] 2.3 Extend `unit_tests/dynamic_recording_smoke.py` with the IPv6 variant of scenario 2-1-20. Use a reachable link-local RTSP source with the Receiver's local interface index. Subscribe to `RecordingConfig/JobState`, configure an auto-created Receiver with `AlwaysConnect` and RTSP/TCP, and verify an Active or PartiallyActive job, searchable footage and a matching PullPoint state change. Document the compatibility form and interface requirements in `docs/NVR_CHANNELS.md`.

## 3. Recording job-state notifications

- [x] 3.1 Update the `JobState` serializer in `onvif_services/RecordingEvents.cpp` to emit the canonical payload QName while retaining the item name in discovery. Assert the exact child QName and cardinality and validate the payload contents against the pinned job-state type.
- [x] 3.2 Extend the filtered PullPoint checks for scenarios 2-1-28, 2-1-29 and 2-1-30. Assert the job token, property operation, aggregate state and track details for initialization, synchronization, start, Idle and deletion. Check that the deleted job is absent from a later snapshot.

## 4. Integration verification

- [x] 4.1 Build the local sources using the documented WSL development workflow and verify the Docker context when using the local engine. Run `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`, `cmake --build build --parallel 2` and `ctest --test-dir build --output-on-failure` in the selected build environment. Record any documented fallback and its limits.
- [x] 4.2 Run `python3 unit_tests/dynamic_recording_smoke.py --binary build/main --contract /path/to/contract` using the pinned June 2026 cache. Run `unit_tests/network_smoke.py` and `unit_tests/event_delivery_smoke.py` against a source-built server with an isolated, authentication-disabled configuration and environment-appropriate addresses. Report any limits on Windows-to-WSL coverage.
- [x] 4.3 After the scoped IPv6 changes, rebuild and rerun CTest, the dynamic recording smoke checks and the network smoke checks. Verify link-local recording in the Windows/WSL setup when available and record any interface or reachability limits separately from the local IPv6 result.
