# Proposal

## Why

The original Media v1 list and lookup failed because they read the wrong catalog path. Clients also need to query supported settings and save edits, but Media v1 has no handlers for `GetVideoSourceConfigurationOptions` or `SetVideoSourceConfiguration`, which explains the empty HTTP 400 reported for Options.

## What Changes

- Return the active device-wide video source configuration inventory to authorized Media v1 clients, including configurations without profile attachments.
- Resolve a configuration from that inventory through `GetVideoSourceConfiguration` and return the ONVIF `NoConfig` fault for an unknown configuration token.
- Report the current profile reference count in both responses and verify the source references against Media v1 `GetVideoSources`.
- Return video source options for the requested configuration, profile, or device and report selector errors as SOAP faults.
- Persist supported edits to an existing video source configuration through Media v1 Set. Expose the fixed capture geometry the emulator supports and report unsupported changes as SOAP faults.

## Capabilities

### New Capabilities

- `onvif-media-video-source-configurations` covers Media v1 discovery, lookup, option queries, and updates of video source configurations.

### Modified Capabilities

## Impact

The change affects the Media v1 handlers on `/onvif/media_service`, their use of the shared media manager and persistent channel catalog, protocol documentation, and regression coverage. It covers Media 24.12 §§5.4.1–5.4.2 and §§5.4.4–5.4.5. [Project ONVIF baseline](../../../docs/NVR_PROTOCOL.md) · [ONVIF Media 24.12](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf)
