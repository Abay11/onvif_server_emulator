# Proposal

## Why

ONVIF clients need to discover the supported idle polarities of a Digital Input, set one, and read it back. The emulator now answers lookup requests, but its fixed `open` polarity and missing `SetDigitalInputConfigurations` handler prevent clients from completing that workflow.

## What Changes

- Accept SOAP 1.2 `GetDigitalInputConfigurationOptions` on `POST /onvif/deviceio_service` under the ONVIF `READ_SYSTEM` access class, including Digest-authenticated requests without a SOAP action header or parameter.
- Return `open` and `closed` as supported idle states for a running Digital Input or as generic device options when the token is omitted. Return the ONVIF `NoConfig` fault for an unknown token.
- Accept SOAP 1.2 `SetDigitalInputConfigurations` on the same route under `ACTUATE`. Apply each batch atomically, persist the configured idle states, and return them through `GetDigitalInputs`.
- Advertise `DigitalInputOptions=true` through DeviceIO capabilities. Interpret a wired input as active when its effective contact differs from its configured idle polarity.

## Capabilities

### New Capabilities

### Modified Capabilities

- `device-io-emulation` gains discovery and configuration of Digital Input idle polarity, including its effect on wired inputs.

## Impact

DeviceIO SOAP handlers and capabilities, the shared Device I/O controller and saved state, wired input state and notifications, SOAP and integration tests, and Device I/O documentation.
