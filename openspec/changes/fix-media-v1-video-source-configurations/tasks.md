# Tasks

## 1. Media v1 video source configuration reads

- [x] 1.1 Route the Media v1 list handler through the manager's active `VideoSource` catalog and use live profile reference counts. Add Boost.Test coverage for a shared configuration, an unused configuration and an empty catalog. Verify exact response entry count, token and bounds fields, and counts after a committed attachment change.
- [x] 1.2 Route the Media v1 single-item handler through the manager's video source token lookup and the same item serialization. Use the existing namespace-aware SOAP parser and fault mapping. Add Boost.Test checks for matching list and lookup entries, the nested `InvalidArgVal/NoConfig` fault for an unknown token, and safe rejection of a missing required token.
- [x] 1.3 Record the Media 24.12 operation contract in `docs/NVR_PROTOCOL.md`. Verify the documented actions, namespaces, parameter cardinality, response shapes and access class against the pinned references in the design.

## 2. Source-built integration checks

- [x] 2.1 Build the affected targets using the `BUILD.md` development workflow with unit tests enabled and run `ctest --test-dir build --output-on-failure`. Record the build and test commands and any environmental limits.
- [x] 2.2 Exercise the Media v1 route on the source-built server with a disposable multichannel configuration. Reuse the profile lifecycle and authentication smoke helpers to verify the default-namespace list request without an action parameter using fresh HTTP Digest credentials, the standard SOAP 1.2 action, token lookup, and the unknown-token fault. Compare source references against `GetVideoSources` and validate representative SOAP payloads with the pinned WSDL and imported XSDs through the existing contract loader.
- [x] 2.3 Run `python3 unit_tests/network_smoke.py` against the source-built server with a separate copy of the default configuration, authentication disabled, and the addresses selected as described in `BUILD.md`. Record the transport checks that ran and any interface limitations.

## 3. Media v1 video source options and updates

- [x] 3.1 Register and implement `GetVideoSourceConfigurationOptions` with `READ_MEDIA`. Add Boost.Test checks for all four selector combinations, distinct channel dimensions, source tokens, required response fields, and SOAP faults for unknown tokens and incompatible pairs. Verify that configuration-specific options describe values accepted by Set.
- [x] 3.2 Register and implement `SetVideoSourceConfiguration` with `ACTUATE`. Reuse the active catalog and validated save path for name changes. Add Boost.Test checks for both valid `ForcePersistence` values, missing or malformed input, unknown tokens, unsupported changes, conflict handling and rollback on a save failure. Verify immediate readback, preserved profile bindings and reference count, and rejection of writes by read-only users.
- [x] 3.3 Extend `docs/NVR_PROTOCOL.md` with Media 24.12 §§5.4.4–5.4.5. Verify the actions against the pinned WSDL and document selector semantics, fixed capture geometry, supported writes, access classes and SOAP faults.

## 4. Options and Set integration checks

- [x] 4.1 Build the affected targets with unit tests enabled in the documented development environment and run `ctest --test-dir build --output-on-failure`. Record the commands and environmental limits.
- [x] 4.2 Run Options and Set against the source-built server with a disposable multichannel configuration and fresh Digest credentials. Reproduce the reported Options request with the default XML namespace and no action parameter, then test the pinned WSDL action. Validate representative Options and Set requests, responses and faults with the pinned WSDL and imported XSDs. Verify that a supported rename survives restart and that an unsupported update leaves both readback and the saved catalog intact.
- [x] 4.3 Run `python3 unit_tests/network_smoke.py` with a separate copy of the default configuration and authentication disabled. Record which SOAP, discovery and RTSP/RTP checks passed and any network limits.
