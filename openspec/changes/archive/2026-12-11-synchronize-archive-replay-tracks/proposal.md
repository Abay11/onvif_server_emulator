# Proposal

## Why

In the captured TCP replay, audio reached the end of a 1,182.296-second range while video had delivered only 8.267 seconds of footage. GStreamer sent an audio RTCP BYE and the VMS then closed the shared connection, cutting off the remaining video.

## What Changes

- Coordinate delivery of negotiated archive replay tracks by their archive timestamps for aggregate forward PLAY with `Rate-Control: no`.
- Complete the selected range across participating tracks before exposing normal end-of-range signaling.
- Cover the captured failure with packet-level regression tests using a deterministic synthetic archive fixture.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains requirements for coordinated replay delivery and end-of-range signaling.

## Impact

Archive RTSP pipelines, PLAY lifecycle, and transport-level smoke tests. The change applies to the existing synthetic archive replay path and forward PLAY. The protocol reference is [ONVIF Streaming 26.06, §§6.5.2, 6.9 and 6.11](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf).
