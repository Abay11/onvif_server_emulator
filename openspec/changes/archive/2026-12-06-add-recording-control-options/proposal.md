# Proposal

## Why

Recording Control does not implement `GetRecordingOptions`. Its current `GetServiceCapabilities` response omits recording capacity, rate limits, and encodings, and Device `GetServices` omits Recording Control capabilities. These omissions prevent ONVIF clients from discovering recording limits.

## What Changes

- Implement `GetRecordingOptions` for existing recording tokens with a schema-valid description of the fixed job, compatible profile, and zero spare jobs and tracks. Use the ONVIF recording fault for an unknown token.
- Advertise `Options`, a nonempty `Encoding` list, positive `MaxRate` and `MaxTotalRate`, and an integral `MaxRecordings` of at least one for the supported recording topology. Document the bitrate model for the synthetic archive.
- Use the same capability values in the direct response and in Device `GetServices` when capabilities are requested.
- Add request, response, fault, and capability consistency checks using the existing recording test infrastructure.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains requirements for reading recording options and discovering Recording Control capabilities.

## Impact

The Recording Control SOAP service, Device service discovery, shared archive and media profile lookups, and recording validation are affected. The protocol baseline is [Recording Control 26.06 §§5.20 and 5.25](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf) with the [repository's pinned ONVIF WSDL and schema bundle](../../../../docs/NVR_PROTOCOL.md).
