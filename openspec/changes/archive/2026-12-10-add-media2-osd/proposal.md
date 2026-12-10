# Proposal

## Why

Live RTSP video carries an elapsed timer that ONVIF clients cannot configure. The emulator needs Media2 OSD controls that let clients discover, edit and remove the overlays they see in live video, including the emulator's date and PTZ displays.

## What Changes

- Implement Media2 OSD discovery and management through `GetOSDs`, `GetOSDOptions`, `CreateOSD`, `SetOSD` and `DeleteOSD`, with capabilities and options that reflect the available renderer.
- Replace the live elapsed timer with editable and removable date/time, PTZ coordinates and active PTZ status on clean startup with the bundled configuration.
- Support plain text, dates, times and combined date/time, with configurable position, font size, foreground and background colors, and transparency. Advertise font family and dynamic PTZ, channel and stream text through emulator extensions.
- Support image overlays from a configured catalog of local PNGs. Clients show or hide an image by creating or deleting its OSD. ONVIF image upload is outside this change.
- Apply accepted edits to open live streams and persist OSD definitions and deletions across restart.

## Capabilities

### New Capabilities

- `onvif-media2-osd` covers discovery, validation, management, and persistence for OSDs associated with a video source configuration.

### Modified Capabilities

- `nvr-live-streaming` renders applicable OSDs in live video and shares encoded video only among streams with compatible overlay output.

## Impact

Affects Media2 and Device capability advertisement, configuration data and schemas, live RTSP pipelines, video producer sharing, and PTZ snapshot consumption. Coverage includes SOAP schema and fault checks, decoded live JPEG frames, and restart behavior.
