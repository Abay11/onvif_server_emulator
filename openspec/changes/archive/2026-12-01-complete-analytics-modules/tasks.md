# Tasks

## 1. Module descriptions and option queries

- [x] 1.1 Resolve the pinned ONVIF 24.12 contract using the cache workflow in `experiments/rtsp_metadata/README.md`. Verify the Analytics WSDL request and response sequences, QName fields, option element declarations, SOAP actions, and the Analytics §6.3 access classes and faults against the design.
- [x] 1.2 Add the ObjectTracker parameter definitions and defaults to the built-in module catalog. Share installed-module serialization across Analytics and Media/Media2. Verify supported versus installed inventory for different tokens, fixed names and QNames, legacy entries, and equivalent parameter readback including defaults.
- [x] 1.3 Register `GetAnalyticsModuleOptions` and emit the configuration-specific options and faults. Verify SOAP responses for an omitted Type, Type qualified through local or inherited namespace bindings, requests using a default element namespace, unknown or unavailable Type, unknown token, and a valid empty result. Assert HTTP Content-Type, SOAP fault subcodes and equality of filtered options with their counterparts in the full list. Validate representative messages with the pinned schema set.

## 2. Module updates and live output

- [x] 2.1 Add transactional `ModifyAnalyticsModules` and optional persisted tracker settings for both catalog modes. Update the JSON schemas and explain defaults and rollback in `docs/ANALYTICS.md`. Add Boost cases for partial updates, invalid values and QName bindings, unknown instances, prohibited type changes, rejected batches, save failures, and reload. Verify both Analytics and Media/Media2 return the committed values and preserve omitted parameters.
- [x] 2.2 Pass the committed settings to live tracker frame publication. Extend scene tests to check likelihood and body descriptor changes, unchanged object identifiers and events, and isolation between two configurations that share a source. Document the settings and their live metadata effects in `docs/RTSP_METADATA.md`.

## 3. Fixed-module behavior and capability discovery

- [x] 3.1 Register `CreateAnalyticsModules` and `DeleteAnalyticsModules` with ACTUATE access and the fixed-instance fault contract. Add SOAP tests for fixed modules, unknown configs/types/names, malformed batches, and rejected access, confirming state stays intact.
- [x] 3.2 Publish consistent flags through Analytics `GetServiceCapabilities`, Device `GetServices` with capabilities included, and the applicable legacy Device `GetCapabilities` field. Update capability assertions and document the fixed lifecycle in `docs/ANALYTICS.md`.

## 4. Integration verification

- [x] 4.1 Build affected C++ targets and run CTest using the documented WSL development workflow in `BUILD.md`. Run the Analytics, scene metadata and network smoke scripts on a disposable config, including schema validation of the SOAP responses and live scene XML where applicable. Record actual commands and environment limits.
- [x] 4.2 Verify through the running server that clients can discover options, update each tracker parameter independently, and read the committed values through Analytics, Media, and Media2 after a restart. Confirm module and sample metadata queries return the advertised types and that attempts to create or delete a fixed instance return SOAP faults without changing its configuration.

## Validation results

The following commands passed in `osrv-dev:latest` on the local Debian Docker
Engine in WSL2. The integration server used a disposable config with authentication
disabled, one-second event generation and a two-second PullPoint timeout. The
module smoke check managed a separate disposable fixture and enabled WS-Security
on restart. The network check used an isolated Docker bridge, with loopback service
access and the container interface for multicast.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 experiments/rtsp_metadata/contract.py /contract
python3 unit_tests/analytics_modules_smoke.py --binary build/main --contract /contract
python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface "$ONVIF_DISCOVERY_INTERFACE_IPV4"
python3 unit_tests/analytics_smoke.py --host 127.0.0.1
python3 unit_tests/scene_metadata_smoke.py --host 127.0.0.1 --contract /contract
```

The cache at `/contract` supplied the pinned ONVIF 24.12 schemas for SOAP
and live scene XML validation. Network coverage was container-local.
