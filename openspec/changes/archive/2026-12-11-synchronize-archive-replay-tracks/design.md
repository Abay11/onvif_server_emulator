# Design

## Context

`ReplayRange` in `rtsp/ArchiveReplay.cpp` selects coverage for SETUP tracks and converts the chosen span to a finite NPT seek. `ConfigureTrackClock` uses that seek to stamp archive UTC into the RTP `0xABAC` extension. Each pay branch currently ends in an independent queue. The captured audio BYE is consistent with the normal GStreamer RTP session behavior on branch EOS. See [proposal.md](proposal.md).

## Goals / Non-Goals

Keep the existing archive range selection, SDP, track payloads, and seek semantics. Scope coordination to unpaced archive PLAY, using the existing TCP and UDP transport negotiation. Reverse replay, live streaming, legacy replay, and extending an open-ended PLAY across future recording updates are outside this change. The finite coverage snapshot remains the emulator's end-of-footage simulation boundary.

## Decisions

1. **Use one ordered delivery path per PLAY.** Initialize the participating set from the intersection of SETUP transports and selected coverage. At archive replay egress, stage RTP per participating track after ONVIF timestamping. Compare the 64-bit archive NTP values, preserve per-track RTP order including JPEG fragments, and use track index for equal timestamps across tracks. Wait for a head packet or a definitive end from each participating track before choosing the earliest head. Use bounded queues with backpressure that permits every branch to publish its next head independently. Raw RTP timestamps use different clocks across tracks. Clock pacing would constrain the transfer rate requested by the client.
2. **Serialize at the transport boundary.** Route coordinated output through one ordered dispatcher before transport submission. For interleaved TCP, RTP and normal-completion RTCP must use an output path whose enqueue order matches wire order. Releasing individual upstream pads in order would leave the independent downstream queues free to reorder delivery. For UDP, preserve sender submission order and allow network reordering. Keep the existing RTP session machinery for sequence numbers, reports, and per-track transport.
3. **Coordinate the end of the selected range.** Treat branch EOS as a local end marker and hold completion signaling until all participating branches have reached their end and their pending RTP has crossed the ordered delivery boundary. Keep cancellation and error handling independent of this normal drain. Preserve the distinction between an ONVIF E flag for an archive coverage boundary, a T flag for the end of track playback, and an RTCP BYE. Verify E at a true gap or end of available footage per ONVIF Streaming §6.3 and preserve zero SR timestamps for unpaced replay per §6.11.
4. **Bind state to the active PLAY.** Retain existing DESCRIBE/SETUP preroll and RTP-Info generation. Arm ordered delivery for the selected PLAY after its response. On a successful Immediate replacement, invalidate queued media and held EOS from the old PLAY before releasing the replacement's media. Preserve an active PLAY after an invalid Range. Flush and wake producers on pause, teardown, disconnect, or shutdown. Keep independent media sessions isolated.

## Risks / Trade-offs

- Waiting for the next track head adds bounded buffering and makes throughput depend on the slowest producer. Keep head publication independent of output backpressure and allow cancellation to wake every blocked producer.
- Sparse metadata can arrive much later than audio. Use a staged next timestamp or definitive end marker for a participating metadata track, and exclude inactive tracks from the wait.
- A downstream transport queue can outlive a seek or reorder completion. Verify the ordering and cancellation contract at the interleaved TCP reader with a slow client and repeated seeks.
