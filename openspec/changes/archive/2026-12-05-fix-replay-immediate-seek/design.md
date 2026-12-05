# Design

## Context

The recorded exchange establishes one unicast UDP video transport from an SDP that also offers Audio and Metadata. The initial PLAY at `13:30:17.354Z` returns `200 OK` with `Rate-Control: no` and delivers RTP past `13:30:28Z`. The client then requests `13:30:23.354Z` with `Immediate: yes` in the same session. The response is `551` and has no `Unsupported` header. The earlier SETUP and PLAY already accepted the `onvif-replay` requirement.

In `rtsp/ArchiveReplay.cpp`, `ReplayRange` resolves the UTC request against archive coverage, translates it to an internal NPT range and stages the archive clock and CSeq. `AdjustPlay` invokes the parent ONVIF client's PLAY handling and then rejects `!rateControl` for immediate PLAY before it pauses or seeks the pipeline. This guard accounts for the difference between the two PLAY requests. The existing UDP regression omits `Rate-Control` and exercises the default pacing mode.

## Goals / Non-Goals

**Goals**

- Use the existing per-media seek and negotiated sender state for both rate-control modes.
- Tie the replacement RTSP reply and the new RTP clock and discontinuity to the same seek.

**Scope**

Forward playback through the embedded archive mounts. The change uses the current archive model and Replay Control interface.

## Decisions

### Keep rate control separate from seek direction

Remove the disabled-rate-control rejection in `AdjustPlay` and retain forward rate validation. Continue to let the parent ONVIF client parse the request and pass its rate-control setting through to GStreamer's PLAY handling. Apply the same internal pause, unsuspend and flushing seek to both modes. Keep the unnegotiated-track gate so preroll can complete with a single UDP video transport. Verify that the inherited PLAY path applies the mode to the completed senders and echoes it in the response. Use the existing GStreamer media and stream rate-control APIs if a sender needs explicit configuration. [GStreamer PLAY hooks](https://gstreamer.freedesktop.org/documentation/gst-rtsp-server/rtsp-client.html) · [GStreamer media rate control](https://gstreamer.freedesktop.org/documentation/gst-rtsp-server/rtsp-media.html#gst_rtsp_media_set_rate_control)

### Switch delivery at the seek boundary

Resolve the archive range before changing running media. Hold delivery through the flush and new preroll, with the selected archive origin and CSeq staged per media. Apply them at the new segment boundary and use GStreamer's RTP-Info for the negotiated tracks. Clear pending replacement state on failures after staging. An invalid range must leave the previous RTP time, mode and CSeq intact.

For `Rate-Control: no`, verify that the transport can send without real-time pacing and that the RTP clock represents synthetic sampling times even though seek uses segment-relative NPT internally. Test the sampling clock and the absolute NTP extension independently. If the sender emits RTCP Sender Reports in this mode, verify the zero NTP and RTP timestamp fields required by the streaming specification.

### Protocol references

- ONVIF Streaming 26.06 §§6.3–6.5, 6.6.3, 6.10 and 6.11 cover the extension, feature tag, UTC ranges, rate control, RTP timestamps, immediate switching and RTCP. [Streaming 26.06](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf)
- Replay Control 21.12 §5.1 governs the existing `GetReplayUri` operation. The project pins the June 2026 `replay.wsdl`, `onvif.xsd` and `common.xsd`. Validate the new RTSP/RTP behavior on the wire and retain the existing SOAP schema checks. [Replay Control 21.12](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf) · [Pinned contract references](../../../docs/NVR_PROTOCOL.md)

## Risks / Trade-offs

- UDP packets already in flight can arrive after the reply. Read continuously across the switch and correlate the first replacement packet with RTP-Info, the new CSeq byte, and the archive timestamp.
- A sender without pacing may run far ahead or reach the end before a slow receiver issues the second PLAY. Use a disposable archive with sufficient remaining coverage, trigger on a received RTP timestamp beyond the target and use bounded receives. Confirm that the switch happens while the original segment is active. Verify pacing separately with a controlled interleaved receiver to avoid treating UDP loss as evidence about delivery rate.

## Migration Plan

Deploy the rebuilt emulator with the existing archive and configuration. Roll back by restoring the prior executable or image.
