# Tasks

## 1. Shared profile lifecycle

- [x] 1.1 Extend the shared manager to create profiles with a requested or generated token and return the committed identity. Test both persistence layouts, reload and first attachment, duplicate or concurrent creation, and preservation of active and saved state on persistence failure.
- [x] 1.2 Enforce the shared capacity during SOAP creation and expose it through both service capabilities. Test a free slot, concurrent creation at the last slot, freeing a slot through the other endpoint, and an existing topology larger than the configured capacity.
- [x] 1.3 Register Media CreateProfile and DeleteProfile with ACTUATE and route Media2 lifecycle operations through the same manager. Add representative requests and responses for both namespaces, including required fields, authorization, duplicate token, unknown profile, capacity and fixed-profile faults. Check response structure against the pinned WSDL and XSD where practical. Update `docs/NVR_PROTOCOL.md` and `docs/NVR_CHANNELS.md` with the contract and capacity behavior.

## 2. Cross-service audio behavior

- [x] 2.1 Exercise create, attach, detach and delete across the two SOAP endpoints in both directions. Check same-channel source and encoder repeat-add and replacement, use counts, channel ownership after detaching, fixed profiles, cross-channel rejection, and the same associations after restart. Provide two compatible source configurations in the replacement fixture.
- [x] 2.2 Verify equivalent Set and readback behavior for supported AudioSource, AudioEncoder, AudioOutput and AudioDecoder settings, including persisted values. Check options by profile token and configuration token, apply advertised settings to the selected configuration, and verify G.711 and G.726 variant selection through attachment. Cover output and decoder attachment using their service-specific dependencies and preserve the catalog and use counts on rejected writes. Exclude AAC-specific cases.
- [x] 2.3 Verify that SOAP can configure incomplete profiles, a complete profile receives the same usable RTSP URI through both services, and deletion removes the route without disrupting an unrelated stream. Exercise forward audio and tagged backchannel using the existing streaming checks and copied configuration.
- [x] 2.4 Scope profile-only audio encoder options to the attached encoder in both services. Cover the MEDIA-3-1-21 sequence with G.711 attached, Set using the returned options, G.726 after reattachment, profile-only queries before attachment, explicit selectors, and generic options. Document the selector behavior.

## 3. Integration validation

- [x] 3.1 Build the local source and run CTest in the documented WSL development workflow. Run `python3 unit_tests/network_smoke.py` against the resulting server with copied configuration. Record the commands, results and environment limits.
- [x] 3.2 Rebuild and rerun CTest, the profile lifecycle and network smoke checks after the encoder options change. Record the result and distinguish the local regression from a run of the external test tool.

## Validation

The local Docker Engine in mirrored WSL2 used the default context and
`osrv-dev:latest`, with the checkout mounted at `/workspace` and the
`osrv-dev-build` and `osrv-dev-ccache` volumes.

- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`,
  `cmake --build build --parallel 2` and
  `ctest --test-dir build --output-on-failure` passed. CTest reported 1/1.
- `python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface "$test_interface"`
  passed against `./build/main` with copied configuration and authentication
  disabled. The container's bridge IPv4 address was used for both discovery
  interface selection and multicast probes. The script verified SOAP endpoints,
  advertised URLs, snapshots, unicast and multicast discovery, and live
  video and audio RTP over TCP and UDP.
- `python3 unit_tests/media_profile_lifecycle_smoke.py --binary build/main --contract /contract`
  passed using a read-only mount of the June 2026 schema cache. It verified
  both SOAP lifecycle contracts, concurrent slot allocation, restart and audio
  settings persistence, track delivery, and route removal.
- `python3 unit_tests/authentication_smoke.py --binary build/main` passed
  for Digest, WS-Security, and combined authentication.
- `python3 unit_tests/rtsp_backchannel_smoke.py --binary build/main` passed
  over TCP, UDP, HTTP, and HTTPS with file capture.
- `python3 unit_tests/rtsp_forward_audio_smoke.py --config "$test_config" --configure`
  prepared a separate fixture. The follow-up run with `--config "$test_config"`
  passed from WSL using its FFmpeg CLI, which is absent from the development
  image. The source-built server used Docker host networking, loopback bind,
  and the WSL receiver's user ID so both could update the fixture. The suite
  verified G.711 and both G.726 packings, stream renewal, and rejected writes.

Windows-native, LAN client, VMS, and physical speaker checks were outside
these runs.

### Encoder options follow-up

- In the same WSL Docker development workflow,
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`,
  `cmake --build build --parallel 2` and
  `ctest --test-dir build --output-on-failure` passed (1/1).
- `python3 unit_tests/media_profile_lifecycle_smoke.py --binary build/main --contract /contract`
  passed with the pinned June 2026 schemas, including Set using the
  advertised settings before and after replacing the encoder.
- `python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface "$test_interface"`
  passed in an isolated Docker network with copied configuration and
  authentication disabled.
- A local replay of the captured MEDIA-3-1-21 profile creation, attachment,
  and options requests returned G.711 at 64 kbps and 8 kHz for the attached
  G.711 token. Set with those values and profile deletion returned HTTP 200.
  The external ONVIF test tool still needs a separate run.
