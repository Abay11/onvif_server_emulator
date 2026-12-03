# Tasks

## 1. Archive editing and persistence

- [x] 1.1 Extend `RecordingArchive` to persist templates and recording-level state history, accept empty timelines, and expose consistent normalized snapshots. Add archive fixture checks for old-format readback, preserved tokens, half-open coverage, and empty-entry reload. Describe the format and downgrade behavior in `docs/NVR_CHANNELS.md`.
- [x] 1.2 Implement checked continuous and randomized generation and atomic multi-channel fill and per-channel clear. Add deterministic tests for both templates, exact and ranged bounds, partial replacement across both window edges, unselected channels, invalid input, and rollback on save failure.

## 2. Template-driven Active simulation

- [x] 2.1 Schedule Active recording and gap phases through the shared archive state transitions used by WebUI and SOAP. Test fixed bounds with a controllable clock, Active mode during a gap, Idle from either phase, repeated mode requests, and stale callbacks after a fill or clear.
- [x] 2.2 Wire startup, durable phase boundaries, shutdown, and retry into the server lifecycle. Test preserved footage after restart, fresh Active recording from startup, absent sources, Idle behavior, failed transition writes, and conservative unclean recovery. Update `docs/architecture.md` and the recording lifecycle in `docs/NVR_CHANNELS.md`.

## 3. Recording Storage WebUI

- [x] 3.1 Extend the authenticated recordings API for coverage, templates, fill, and per-channel clear. Exercise administrator and same-origin guards, profile binding, selected-channel isolation, invalid requests, and atomic storage error responses in the admin API tests. Update the endpoint documentation in `docs/WEB_UI.md`.
- [x] 3.2 Add the period and template fields, channel selection and explicit Select all, gap-aware coverage display, and confirmed per-channel clear to `/admin/recordings`. Verify one, multiple, and all-channel fill, reload, validation feedback, and both Active and Idle clear in a browser using a disposable configuration.

## 4. Recording Search

- [x] 4.1 Register `FindEvents` and `GetEventSearchResults` with READ_MEDIA and add typed search sessions. Verify WSDL action and XML shape, scope union, topic and content filtering, ordering, limits, paging and completion, session expiry, state and end behavior, and representative faults using the pinned schema cache and semantic SOAP tests.
- [x] 4.2 Build track coverage and recording-mode events from the common archive snapshot and keep recording summary, information, and media attributes safe for empty recordings. Test real and virtual states at recorded and gap boundaries, reverse search, edits between result pages, and shared recording and track identities. Update the reference and simulation scope in `docs/NVR_PROTOCOL.md` and `docs/NVR_CHANNELS.md`.

## 5. Replay

- [x] 5.1 Use normalized archive coverage for RTSP PLAY range selection and preserve the clock offset and JPEG signaling. Assert on the wire that PLAY inside footage works, PLAY in a gap starts the next eligible fragment with its UTC RTP timestamp, and empty, cleared, or out-of-range requests return `457` without replay RTP. Document the forward single-fragment simulation boundary and start behavior in `docs/NVR_CHANNELS.md`.

## 6. Integration

- [x] 6.1 Run a disposable end-to-end archive scenario that fills selected channels, restarts an Active job, reads the saved coverage from the WebUI API, verifies matching SOAP search and media attributes, and replays or rejects the same positions. Clear one channel and verify persistence and isolation from other channels.
- [x] 6.2 In the WSL development workflow from `BUILD.md`, build the local source with unit tests enabled, run `ctest --test-dir build --output-on-failure`, and run `python3 unit_tests/network_smoke.py` against the locally built server using the documented environment and disposable configuration. Record the commands, results, and environment limits.

## Validation results

The WSL2 Docker Engine used the Debian Trixie `osrv-dev:latest` development
image with the checkout mounted read-only and a separate build volume.

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON` and `cmake --build build --parallel 2` passed.
- `ctest --test-dir build --output-on-failure` passed.
- `python3 unit_tests/recording_storage_smoke.py --contract /contract` passed with the pinned ONVIF 26.06 cache and disposable three-channel configuration.
- `python3 unit_tests/recording_storage_browser.py` passed in the Chromium/Selenium container against the same source-built executable.
- `python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface 127.0.0.1` passed with SOAP authentication disabled in a disposable copy. The server and client used the same container network namespace. The run covered local multicast discovery and TCP/UDP RTP. Windows-host, LAN, and VMS acceptance were outside this run.
