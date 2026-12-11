# Proposal

## Why

The Detectors page offers predefined event formats. Administrators need to produce their own ONVIF notifications to test how clients discover and consume events with different topics, source identities, and typed payloads.

## What Changes

- Add a custom detector editor to the existing Detectors page. Administrators can create, edit, delete, enable, and run a detector once or automatically at a configured interval.
- Let administrators select an existing topic branch or enter a valid `ParentTopic` path and supply the event's final topic name. Show the resulting topic in the editor.
- Let each `Source` field use a fixed value or bind to an existing channel, video source, analytics configuration, or analytics rule. Let each `Data` field declare an XML Schema type for int, bool, double, or string and use a fixed value, a numeric range, or a set of allowed values as appropriate.
- Apply successful saves without a restart and persist them across restarts. Advertise the current topics and matching field descriptions in both generated and configured-file `GetEventProperties` responses.

## Capabilities

### New Capabilities

- `custom-detector-events` covers administrator-defined synthetic event formats, generation, and ONVIF discovery.

### Modified Capabilities

## Impact

- Affects the embedded Detectors page, its administrator JSON API, the event configuration save path, event generation, topic discovery, and subscription filtering.
- Uses the shared event pipeline for PullPoint, the event journal, and configured RTSP event metadata. The feature defines transient emulator events and uses the existing ONVIF Events operations.
