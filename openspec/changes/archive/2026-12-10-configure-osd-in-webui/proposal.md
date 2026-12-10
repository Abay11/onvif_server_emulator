# Proposal

## Why

Administrators currently need a Media2 client to configure overlays on live video. The WebUI should offer the same controls alongside the other live settings for each channel.

## What Changes

- Add a Live video OSD panel to NVR Channels. Select an active channel and video source configuration, see which profiles share it, and list, create, edit, or delete its overlays, including bundled defaults.
- Expose the implemented Media2 options for text, date and time, placement, font and colors, ordered dynamic fields, and installed PNG images. Show capacity and available settings for the selected source configuration.
- Apply successful edits immediately to live video and persist them through the catalog shared with Media2. Reject stale or failed edits and keep the draft available for correction or review.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-channel-configuration` gains live OSD management in the channel administration interface.

## Impact

- Affects the embedded NVR Channels page, authenticated administration JSON API, shared OSD options and catalog access, and their tests and documentation.
- Media2 remains the protocol contract. The administration API uses the same source associations, validation, catalog, and live compositor.
- Image selection uses installed assets. Asset administration and temporary text are outside the scope of the editor.
