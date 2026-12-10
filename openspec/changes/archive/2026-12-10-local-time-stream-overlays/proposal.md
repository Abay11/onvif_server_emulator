# Proposal

## Why

Live video date and time overlays currently display UTC. Archive replay displays a pipeline timer, so viewers cannot match the time burned into the video to the recording cursor.

## What Changes

- Display live wall-clock date and time in the emulator process's local time zone using each live OSD's selected format.
- Burn the recorded date and time into archive replay video in that same local time zone. Each frame shows the instant in its ONVIF RTP extension (`0xABAC`). At a seek, playback shows the archive point selected for the request.
- Give archive replay its own built-in date and time overlay, independent of the live OSD catalog and its Media2 and WebUI controls.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-live-streaming` uses local wall-clock time for existing live date and time overlays.
- `nvr-embedded-recording` shows the selected recording time directly in replay video.

## Impact

- Live rendering in `rtsp/OsdRenderer.cpp` and archive replay in `rtsp/ArchiveReplay.cpp`.
- Live OSD and replay documentation, along with decoded-frame smoke checks. The NTP timestamp in the replay RTP header continues to represent absolute UTC. [ONVIF Streaming 26.06 §6.3](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf#page=28)
