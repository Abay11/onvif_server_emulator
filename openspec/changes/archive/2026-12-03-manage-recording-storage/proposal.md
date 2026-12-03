# Proposal

## Why

Recording Storage can start and stop jobs, but administrators need to construct reproducible archive scenarios for ONVIF clients. A single saved timeline must drive the WebUI, recording event search, and replay so clients can discover and play the same footage.

## What Changes

- Let administrators fill a historical period for one channel, an explicit subset, or all channels, using a continuous or randomized template. Replace footage inside the chosen period and preserve footage outside it.
- Add a per-channel action to clear recorded footage while retaining the recording and job identities.
- Save generated footage, channel templates, and job state in `recording_archive.json`. Active jobs simulate new footage using the saved template from startup or activation. Idle jobs retain history.
- Implement ONVIF recording history through `FindEvents` and `GetEventSearchResults`, using the same archived footage as `GetMediaAttributes` and Replay.
- Start forward Replay requested in a gap at the next available recorded fragment within the requested range, following ONVIF Streaming 26.06 §6.5.4.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `nvr-embedded-recording` gains historical fill, per-channel clearing, persistent template-driven recording, archive event search, and explicit Replay start selection.

## Impact

- Recording Storage at `/admin/recordings` and its authenticated JSON API.
- Shared `RecordingArchive` persistence, job transitions, and active recording scheduling.
- Recording Search SOAP operations and GStreamer archive Replay range handling. See [NVR protocol references](../../../../docs/NVR_PROTOCOL.md).
