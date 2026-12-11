# Tasks

## 1. DeviceIO operation

- [x] 1.1 Register the DeviceIO handler with `READ_SYSTEM`, validate the optional token against the running input inventory, and serialize the fixed option or `NoConfig` fault. Add public-route checks in `unit_tests/device_service_tests.cpp` for known, omitted, empty, missing and malformed tokens, including generic lookup with zero inputs and a token missing after restart. Assert response elements, SOAP fault subcodes and the capability flag returned by both discovery paths.
- [x] 1.2 Exercise the Digest challenge and retry on the DeviceIO route using fresh test credentials and a server-issued nonce. Confirm that the default-namespace SOAP 1.2 request for `digital_input0` succeeds without an action parameter and that authentication or role failures return the configured challenge or SOAP fault.
- [x] 1.3 Extend `unit_tests/device_io_smoke.py` to validate representative request and response elements against the pinned DeviceIO WSDL schema and the unknown-token fault envelope against SOAP 1.2. Assert namespaces, option cardinality, idle value and fault subcodes separately. Update `docs/DEVICE_IO.md` with the fixed-polarity compatibility behavior and verify that the documented request matches the schema and tests.

## 2. Integration validation

- [x] 2.1 Build the local source with unit tests enabled in the documented Docker `dev` target and run `ctest --test-dir build --output-on-failure`. Run `python3 unit_tests/device_io_smoke.py --binary build/main --contract /path/to/contract` with the prepared ONVIF 26.06 schema cache and verify the existing relay and event checks alongside the new request.

## 3. Digital Input configuration

- [x] 3.1 Add per-input idle polarity and a serialized, atomic batch update to the shared Device I/O controller. Verify loading older state with the default `open`, persistence across restart, rollback on validation or write failure, contact interpretation with both polarities, and transition suppression on a repeated setting.
- [x] 3.2 Register `SetDigitalInputConfigurations` under `ACTUATE`, return saved settings in `GetDigitalInputs`, advertise both supported idle values and update both capability paths. Verify the default-namespace Digest request without an action, successful multi-input updates, omitted `IdleState`, authorization failures, and atomic faults for unknown tokens and invalid settings. Update the existing lookup tests for the two values and the enabled capability.
- [x] 3.3 Extend `unit_tests/device_io_smoke.py` to validate setter and getter exchanges against the pinned DeviceIO WSDL, check SOAP fault envelopes and stored values, and observe effective polarity transitions through PullPoint and RTSP metadata. Update the request examples, persistence defaults, capability description and event polarity in `docs/DEVICE_IO.md`.

## 4. Integration validation for Digital Input configuration

- [x] 4.1 Build the local source in the documented Docker `dev` target with tests enabled, run `ctest --test-dir build --output-on-failure`, and run `python3 unit_tests/device_io_smoke.py --binary build/main --contract /path/to/contract --network` with the pinned 26.06 schema cache. Confirm the new configuration checks and the relay, event and network regressions pass.
