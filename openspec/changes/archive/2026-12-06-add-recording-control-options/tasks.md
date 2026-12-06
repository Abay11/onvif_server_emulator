# Tasks

## 1. Recording options

- [x] 1.1 Register `GetRecordingOptions` with `READ_MEDIA`. Validate request structure and token type, resolve the archived recording and its bound profile, and serialize the job and track options. Add Boost.Test endpoint coverage for a live or retained recording, an unavailable profile, malformed input, unknown and job tokens, and denied access.
- [x] 1.2 Extend `unit_tests/recording_storage_smoke.py` to check the pinned WSDL action and validate representative options requests, success responses, and the `NoRecording` fault. Exercise a token obtained through `GetRecordings` before and after the archived footage is cleared. Document the operation and fixed binding in `docs/NVR_PROTOCOL.md` and `docs/NVR_CHANNELS.md`.

## 2. Recording Control capabilities

- [x] 2.1 Build the shared startup capability payload from the configured channels, supported archive encodings, and saved entries. Return it for an empty Recording Control `GetServiceCapabilities` with `PRE_AUTH`. Add Boost.Test coverage for positive finite rates, integral capacity, a nonempty encoding list, and stable values across empty and populated archives. Include video-only and audio-enabled configurations, and verify that a retained channel counts once.
- [x] 2.2 Include the same payload in the Recording Control entry in Device `GetServices`. Extend the capability smoke check to validate both SOAP representations against the pinned schemas and compare the values over HTTP and HTTPS. Check both forms of the include flag and the disabled service case. Document the simulator's per-recording and aggregate rate calculation and the configured capacity.

## 3. Integration validation

- [x] 3.1 Build and run CTest in the documented WSL development environment using the Docker `dev` target where available. Use `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`, `cmake --build build --parallel 2` and `ctest --test-dir build --output-on-failure`. Record the commands run and any fallback.
- [x] 3.2 Prepare the pinned ONVIF 26.06 contract cache with `python3 experiments/rtsp_metadata/contract.py --prepare --release 26.06 /path/to/contract`. Run `python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /path/to/contract` and run `python3 unit_tests/network_smoke.py` against the locally built server with a disposable configuration and the documented network settings. Record any validation limits.

### Validation results

The repository's Docker `dev` image ran on the local Debian Docker Engine
under WSL2. The Debug build and full CTest suite passed in a fresh Docker
build volume using the commands below.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

The recording and network smoke tests passed against the source
build with disposable configurations and both client and server on loopback
inside the same container. The following commands ran in the container.

```bash
python3 experiments/rtsp_metadata/contract.py --prepare --release 26.06 /contract
python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /contract
python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface 127.0.0.1
```

The network test covered unicast and multicast discovery and live TCP and UDP
RTP. The Recording Control smoke checks covered the pinned SOAP request,
response and fault schemas and capability consistency across HTTP and HTTPS.
