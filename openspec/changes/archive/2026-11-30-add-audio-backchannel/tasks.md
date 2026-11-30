# Tasks

## 1. Channel topology and administration

- [x] 1.1 Add the per-channel Audio Output schema, catalog entries, stable tokens, and profile references through `ChannelTopology` and `MediaProfilesManager`. Extend topology and save/load tests for 32-channel topology, distinct ownership, invalid settings, and atomic failure.
- [x] 1.2 Add Audio Output settings and eligible profile selection to the existing channel editor. Update the bundled example and configuration documentation. Verify that valid choices survive restart, stale revisions fail, and invalid format or directory settings preserve the previous configuration.

## 2. ONVIF service contract

- [x] 2.1 Derive audio output capability counts and output inventory from the active catalog in Device, DeviceIO, and the applicable legacy Media operation. Add SOAP checks for zero and multiple outputs, matching tokens, namespace, action and response structure, and the DeviceIO access class.
- [x] 2.2 Implement Media audio output and decoder list, get-by-token, compatible, options, set, add and remove handlers. Implement Media2 list and options filters, set, profile serialization, and generic profile configuration operations for the same entities. Add schema checks and semantic tests for persistent updates, computed UseCount, full duplex, spuported gain, token scope, authorization, invalid options, and dependency faults.

## 3. Receive pipeline and destinations

- [x] 3.1 Create the shared codec table and GStreamer receive branches for both G.711 laws and the four G.726 rates. Use independent reference RTP and PCM vectors to verify sample rate, decoded audio, G.726 packing, and handling of unknown or malformed payloads. Check the selected plugins on the Docker dev target and document any package or distribution obligations with dependency changes.
- [x] 3.2 Implement speaker and file destinations, applying the advertised gain to decoded audio. Add file tests for raw PCM samples, readable WAV and MP3 output, distinct filenames, and clean closure. Exercise speaker mode through the host default audio device and document playback and file mounts for Linux and WSL2.
- [x] 3.3 Cover unavailable plugins and destination failures at their application entry points. Verify startup diagnostics for missing enabled-mode plugins and verify that a sink error during streaming releases the session's receive resources without interrupting another channel.

## 4. RTSP and session integration

- [x] 4.1 Integrate receive media with eligible live profile factories, using the existing RTSP URI and encoded video producer. Add SDP tests for all six mappings on the first tagged DESCRIBE, forward-only SDP without the tag, and RTSP 551 with Unsupported on ineligible profiles. Verify that a SOAP attachment change updates new sessions at the same URI.
- [x] 4.2 Implement channel-scoped ownership and cleanup for RTSP SETUP, PLAY, TEARDOWN, disconnect, timeout, and orderly shutdown. Verify RTSP 453 for competing sessions on different profiles of one channel, independent concurrent channels, and finalized captures after closure.
- [x] 4.3 Extend the RTSP smoke client to exercise tagged SETUP/PLAY with inbound RTP over UDP, interleaved TCP, HTTP and HTTPS. Verify captured audio and continued forward video, audio, and metadata. Document the backchannel negotiation and the separation of session state from the shared video producer in the architecture and network guides.

## 5. Integration verification

- [x] 5.1 Build the affected targets and run CTest in the documented WSL Docker dev workflow using `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`, `cmake --build build --parallel 2`, and `ctest --test-dir build --output-on-failure`. Record commands and any environment limits.
- [x] 5.2 Run `python3 unit_tests/network_smoke.py`, the RTSP tunnel regression, and the backchannel smoke tests against a locally built server with copied settings. Verify Media and Media2 discovery through captured audio under concurrent multichannel load and check speaker playback with an accessible default device.

## 6. Explicit catalogs and enabled defaults

- [x] 6.1 Require an explicit per-channel destination mode and output/decoder catalog entries for enabled channels. Update loader, schemas, and channel editor persistence to save and validate those entries, including explicit disabled configurations.
- [x] 6.2 Add matching audio output and decoder catalogs and live profile token references to both bundled configuration files. Set the bundled channel to File/WAV/`/tmp`. Update affected configuration fixtures, WebUI expectations, and documentation.
- [x] 6.3 Build and run CTest in the WSL Docker dev workflow. Build the runtime image and start it with its bundled settings. Verify both live profile backchannels on first startup via Media and Media2, the output inventory, and a readable WAV capture after teardown. Run the existing network and RTSP tunnel regressions with copied settings.

## Validation record for the initial implementation

The WSL Docker `dev` target used GStreamer 1.26.2. These commands completed
successfully with copied test configurations and the WSLg PulseAudio socket
mounted for the speaker check:

```sh
docker build -f docker/Dockerfile --target dev -t osrv-dev:latest .
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 -B unit_tests/rtsp_backchannel_smoke.py --binary build/main --contract /tmp/osrv-backchannel-contract --speaker --session-timeout
python3 -B unit_tests/rtsp_http_smoke.py --binary build/main --network-smoke
```

The tunnel test also ran `unit_tests/network_smoke.py`. WS-Discovery timed out
during the mirrored WSL host-network run. The isolated Docker bridge run passed
unicast and multicast discovery, UDP and TCP media, and the live/replay tunnel
matrix. Windows and VMS acceptance was outside these checks.

## Validation record for explicit catalogs and enabled defaults

The WSL Docker Engine built the dev and runtime images locally. The dev build
and regression commands passed with GStreamer 1.26.2.

```sh
docker build -f docker/Dockerfile --target dev -t osrv-dev:latest .
docker build -f docker/Dockerfile --build-arg BUILD_JOBS=2 -t osrv-image:backchannel-defaults .
# In the dev container
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 -B unit_tests/config_schema_tests.py
python3 -B unit_tests/rtsp_http_smoke.py --binary build/main --network-smoke
python3 -B unit_tests/rtsp_backchannel_smoke.py --binary build/main
# In the Chromium validation container, using the same dev build
python3 -B unit_tests/configuration_ui_browser.py --binary build/main
```

The tunnel regression ran `unit_tests/network_smoke.py` using copied settings.
Unicast and multicast discovery, UDP and TCP media, and the HTTP/HTTPS
live and replay tunnel matrix passed on the isolated Docker bridge.

The runtime image started with its bundled settings and WS-Security enabled.
Device and DeviceIO reported one output, `AudioOutput_Channel0`. Both Media and
Media2 resolved both bundled profile URIs. The first tagged DESCRIBE offered all
six payload mappings for each profile. After interleaved RTP and TEARDOWN, each
session finalized a readable mono 8 kHz, 16-bit WAV in the container's `/tmp`.
The final checks focused on file capture and isolated networking.
