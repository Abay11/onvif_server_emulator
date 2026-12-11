# Proposal

## Why

ONVIF clients need to exercise camera and NVR alarm wiring with consistent input and relay state across the administration UI, SOAP and event delivery. Today the Detectors page exposes periodic digital-input simulation, DeviceIO advertises an input count without listing those inputs, and Device Management returns an empty relay list.

## What Changes

- Add an Input / Output page for the IPC or NVR with independent Digital Input and Relay counts, live input LEDs and relay contact indicators, and per-input Run once.
- Ship two normally open bistable Relay Outputs in the default configuration. Let administrators configure and switch each relay in Input / Output. Deliver the resulting relay and linked-input state changes to matching ONVIF subscribers.
- Move the device-wide Digital Input simulation controls from Detectors to Input / Output. Preserve legacy input tokens and automatic simulation settings on upgrade.
- Let administrators connect each relay to selected inputs, including multiple inputs, and propagate physical contact changes to their effective states.
- Publish the shared inventory, relay settings and actuation through DeviceIO and the applicable Device Management compatibility operations. Publish input and relay property states through Events and the existing Media/Media2 event metadata path.
- Let administrators add selected device input and relay states to live OSDs and see changes in current streams.
- Let each channel select synthetic video or a JPEG file source so both can show the same device I/O state concurrently.

## Capabilities

### New Capabilities

- `device-io-emulation` covers the device-wide I/O inventory, WebUI controls, virtual wiring, SOAP operations and event delivery.

### Modified Capabilities

- `web-ui-navigation` adds the Input / Output page and its navigation behavior.
- `nvr-channel-configuration` adds selectable device I/O status fields to the live OSD editor.
- `onvif-media2-osd` extends the existing emulator text options to round-trip device I/O selections.
- `nvr-live-streaming` renders live device I/O states on video.

## Impact

Affects shared server state and configuration, DeviceIO, Device Management, Events and the Media/Media2 metadata integration, WebUI pages, and the OSD catalog and renderer. The protocol and compatibility decisions are recorded in the design. Channel analytics keeps its device-independent detector model.
