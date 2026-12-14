# Proposal

## Why

Recording Storage currently hides each channel's UTC intervals in an expandable text list. Finding a day with footage or seeing where recording stopped requires reading individual timestamps.

## What Changes

- Add an archive coverage panel to Recording Storage with a channel selector, a monthly calendar that marks dates with footage, and a timeline for the selected date.
- Draw recorded portions as filled segments and gaps as empty space. Provide an hour view and exact interval details for inspecting short recordings.
- Use the browser's local time zone for calendar dates and timeline labels, and show the zone alongside the view.
- Keep a compact coverage summary in the recording table. Browsing the archive is independent of the historical fill selection, job controls, and clear confirmation.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains calendar and timeline requirements for the existing Recording Storage archive view.

## Impact

The change affects the embedded Recording Storage page, its browser script and styles, operator documentation, and the Chromium regression test. The browser uses the existing channel coverage returned by `GET /admin/api/recordings`. Playback, archive persistence, recording mutations, and ONVIF/RTSP interfaces are outside the scope of this change.
