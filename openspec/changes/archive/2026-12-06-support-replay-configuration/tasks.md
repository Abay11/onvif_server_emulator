# Tasks

## 1. Replay SOAP configuration

- [x] 1.1 Add server-owned timeout state and shared default and bounds. Cover equivalent duration forms, both boundaries, overflow, malformed durations and unsupported values with Boost.Test.
- [x] 1.2 Register the getter and setter in Replay Control. Extend the HTTP fixture in `unit_tests/device_service_tests.cpp` to verify the reported default-namespace request, the prefixed form, set/get round trips, empty setter response, and namespace, cardinality and value faults with the previous timeout retained. Validate representative messages against the Replay WSDL's schema and its imports where practical.
- [x] 1.3 Check the existing ONVIF authorization policy with `READ_MEDIA` and `ACTUATE`. Extend authentication coverage to exercise successful requests and denied writes without state changes.
- [x] 1.4 Advertise the shared `SessionTimeoutRange` in the Replay capability builder. Update the existing direct Replay and Device tests to check the same two bounds before and after a setter call.

## 2. RTSP replay integration

- [x] 2.1 Apply the configured timeout at replay session establishment. Extend replay smoke coverage to check the first SETUP response, a subsequent track SETUP, session renewal by RTSP and unicast RTCP, and expiration with RTSP 454. Check archive and legacy mounts, a tunneled replay SETUP and isolation from the timeout of live sessions.
- [x] 2.2 Document the supported SOAP operations, timeout range and units, reset-on-restart behavior and session lifetime in the replay section of `docs/architecture.md`. Include the normative links from the design and verify that the documented behavior matches the tests.

## 3. Integration validation

- [x] 3.1 From WSL, verify the Docker context and use the development target in `BUILD.md` to configure the Debug build with `ENABLE_UNIT_TESTS=ON`, run `cmake --build build --parallel 2` and run `ctest --test-dir build --output-on-failure`.
- [x] 3.2 With a copied configuration and authentication disabled as the smoke scripts require, run the focused replay checks and `python3 unit_tests/network_smoke.py` against the built emulator using the actual listener, advertised IP and multicast interface. Report the commands and any network validation limits.
