# Proposal

## Why

Live ObjectTracker frames currently follow the Line Detector sampling interval, which defaults to 30 seconds. An ONVIF client sees a stationary bounding box between samples and then a jump, making the simulated object difficult to follow.

## What Changes

- Publish live ObjectTracker observations with a target interval of 200 ms (5 Hz). Update the box and center along the simulated trajectory and keep the same object ID throughout a track.
- Keep detector rule evaluation and recognition on their current schedules. Preserve the matching object ID and sample timestamp when a line-crossing notification corresponds to a tracker frame.
- Respect the live profile's existing analytics association and module selection. Keep the synthetic track active when automatic Line Detector notifications are disabled.
- Enable scene analytics in both shipped metadata configurations so the main profile publishes scene frames at startup.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-channel-analytics` covers scene analytics defaults, live ObjectTracker cadence, moving geometry, and its relationship to rule notifications.

## Impact

- Affects the synthetic line sampling generator, scene publication in `AnalyticsRules`, and the live RTSP scene metadata checks. Existing event settings and persisted analytics module settings remain compatible.
- The 200 ms interval is a proposed emulator default. The existing ONVIF metadata schema and RTSP transport continue to carry the observations. See the [ONVIF Analytics 24.12 Scene Description](https://www.onvif.org/specs/2412/ONVIF-Analytics-Service-Spec-v2412.pdf).
