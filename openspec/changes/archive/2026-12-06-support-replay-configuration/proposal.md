# Proposal

## Why

ONVIF clients receive an empty HTTP 400 for a valid `GetReplayConfiguration` request because Replay Control registers handlers only for `GetReplayUri` and `GetServiceCapabilities`. Clients need to read and update the replay session timeout through the two Replay Configuration operations defined by ONVIF.

## What Changes

- Implement SOAP 1.2 `GetReplayConfiguration` and `SetReplayConfiguration` on the existing Replay Control endpoint, with their ONVIF access classes and faults.
- Report a default session timeout of 60 seconds and allow authorized clients to configure a whole-second timeout from 10 to 3600 seconds for new replay RTSP sessions. The setting is scoped to the running server.
- Advertise the supported range consistently in the direct Replay capability response and the Replay entry in Device `GetServices`.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains Replay Configuration and advertises the supported timeout range.

## Impact

Replay SOAP handlers, the shared Replay capability builder and the RTSP session setup path are affected. Verification covers SOAP shape and faults, authorization, capability discovery and observed replay session behavior. The protocol baseline is [Replay Control 21.12, §§5.2–5.5](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf), published in the [ONVIF June 2026 specification set](https://www.onvif.org/profiles/specifications/specification-history/june-2026/).
