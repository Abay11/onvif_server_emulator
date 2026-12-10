# Tasks

## 1. OSD settings and storage

- [x] 1.1 Define validated seed, image asset and durable OSD state formats and add a bundled configuration with date/time, two PTZ text entries and one selectable local PNG. Document enabling and disabling image support, and cover bundled, older, empty and invalid settings in configuration checks.
- [x] 1.2 Implement source-scoped OSD state, token assignment, options-backed validation and atomic mutations. Add Boost.Test coverage for limits, source isolation, concurrent creation, failed persistence, restart readback and staying empty after deleting all defaults.
- [x] 1.3 Implement local PNG validation, loading and lookup by advertised device URI. Test selection of the bundled asset, rejection of unlisted or invalid assets, and absence of Image options with an empty asset catalog.

## 2. Media2 contract

- [x] 2.1 Register the five Media2 OSD handlers and share capability generation with Device `GetServices`. Verify capabilities, access classes, supported options and token selection using representative SOAP requests and responses.
- [x] 2.2 Implement standard text styles, positions and text/image payload serialization together with the documented font and dynamic text extensions. Add XML schema and semantic checks against the pinned June 2026 ONVIF contract, including `GetOSDsResponse` element names, extension round trips and preserving extension settings through standard client updates.
- [x] 2.3 Exercise the SOAP lifecycle and fault paths for missing or unknown tokens, unsupported options, exhausted capacity, source reassignment, insufficient role and failed persistence. Document the operations, supported options, extension contract and the local image behavior in the protocol and configuration documentation.

## 3. Live video composition

- [x] 3.1 Resolve overlay context from the active video source configuration, owning channel, profile and PTZ node. Verify channel and stream numbering, rename behavior, separate PTZ nodes, profiles without PTZ and manual alias mapping with representative profile fixtures.
- [x] 3.2 Implement and package the text and PNG compositor and replace the elapsed timer in the synthetic, file-backed and manual alias live pipelines. Document font dependencies and UTC date/time. Check decoded frames for text style, normalized placement, image creation and deletion, date/time, and independent PTZ coordinates and status during movement, preset recall and tour dwell.
- [x] 3.3 Update RTSP producer keys and rebind active subscriptions when OSD output diverges or becomes compatible. Extend JPEG smoke coverage to verify reuse for equivalent profiles, different numbers after an edit on already open sessions, deletion, clean disconnect, and continued delivery to unaffected profiles. Update the live-streaming architecture documentation.

## 4. Integration verification

- [x] 4.1 Build the affected targets in the documented WSL Docker `dev` workflow, run CTest, and run `unit_tests/network_smoke.py` against a running server using a configuration copy. Run the JPEG video and PTZ smoke checks and the Media2 schema coverage, and record commands, results and environment limits.

## Verification

Built the affected targets on the local Debian Docker Engine in mirrored WSL2
using the documented cached `osrv-dev:latest` image and the added
`libpango1.0-dev` package. The fresh image build was stopped during slow Debian
package downloads. The final Dockerfile passed `docker build --check -f
docker/Dockerfile --target dev .`.

The following checks passed in WSL Docker.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 scripts/validate_configs.py
python3 unit_tests/config_schema_tests.py
python3 unit_tests/media2_osd_smoke.py --binary build/main --contract /contract
python3 unit_tests/jpeg_video_smoke.py --binary build/main --contract /contract
python3 unit_tests/ptz_smoke.py --binary build/main --contract /contract
python3 unit_tests/network_smoke.py --host "$container_ipv4" --advertised-ip "$container_ipv4" --multicast-interface "$container_ipv4"
```

The schema tests used the pinned 26.06 contract. Network smoke used a disposable
configuration and the IP of the isolated Docker bridge container for both
advertisement and discovery. Unicast and multicast discovery and video/audio
RTP over TCP and UDP passed there. Discovery timed out over WSL host loopback.
Windows and LAN client acceptance remains outside this verification.
