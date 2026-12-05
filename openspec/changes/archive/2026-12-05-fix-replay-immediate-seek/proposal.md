# Proposal

## Why

Archive replay rejects a second RTSP PLAY with `Immediate: yes` and `Rate-Control: no` with `551 Option not supported`, even though the same session accepted its initial PLAY with `Rate-Control: no`. Clients using this mode need to seek within an established session while retaining the negotiated RTP transport.

## What Changes

- Allow an immediate replacement PLAY for forward archive replay with rate control disabled and preserve that mode when starting the replacement segment.
- Verify that the success response identifies the replacement RTP and that the first packet carries the selected archive time, the new PLAY sequence byte, and the discontinuity flag.
- Extend recording replay checks with a video-only UDP session that sends `Rate-Control: no` on both PLAY requests. Retain coverage of default pacing and interleaved replay.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` covers immediate archive repositioning with client-controlled playback speed and the matching RTP timing.

## Impact

The change affects the embedded archive RTSP/RTP path in `rtsp/ArchiveReplay.cpp`, the recording replay smoke checks, and the replay documentation. It uses the existing Replay Control SOAP entry point and configuration.
