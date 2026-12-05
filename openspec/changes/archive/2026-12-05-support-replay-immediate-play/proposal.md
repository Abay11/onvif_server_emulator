# Proposal

## Why

Initial archive playback can succeed over RTP/UDP while a second PLAY with `Immediate: yes` in the same RTSP session returns `503 Service Unavailable`. ONVIF Streaming 26.06 §6.10 requires this request to replace the current playback and mark the RTP discontinuity. [ONVIF Streaming 26.06](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf#page=34)

## What Changes

- Accept a forward PLAY with `Immediate: yes`, `Require: onvif-replay`, and an absolute UTC range during archive playback. Start from the selected archived time in the existing RTSP session.
- Send RTP for the new playback with the new PLAY's sequence identifier and set the discontinuity bit on its first packet for each configured transport stream in the session.
- Apply existing archive coverage and gap rules to the new range. Reject an unavailable range with RTSP `457 Invalid Range` while the current segment continues.
- Cover the reported video-only UDP setup on a recording with Video, Audio, and Metadata, plus interleaved TCP and a session with multiple tracks set up.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains immediate repositioning during forward ONVIF archive replay.

## Impact

- `rtsp/ArchiveReplay.cpp` owns archive PLAY range selection and per-media RTP timestamping. The change may also affect the archive integration in `RtspServer.cpp`.
- `unit_tests/recording_storage_smoke.py` and the existing RTSP test helpers provide the network regression coverage. `docs/NVR_CHANNELS.md` records client behavior and validation.
- The scope is forward synthetic archive replay using the existing recording URI, archive format, SOAP contract, and GStreamer dependencies.
