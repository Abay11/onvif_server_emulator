# Design

## Context

The archive mount returned by `GetReplayUri` builds an independent synthetic GStreamer pipeline per media instance. It uses a seekable source for each archived track and attaches `rtponviftimestamp` downstream of each payloader. `ReplayRange` in `rtsp/ArchiveReplay.cpp` handles `pre-play-request`, selects a contiguous interval, translates the request to a bounded NPT range starting at zero, and stages the NTP offset and CSeq for downstream SEGMENT events. It currently has no branch for `Immediate` or for an already-playing session.

The failure occurs when a recording advertises JPEG, PCMU, and Metadata and the client sets up only JPEG via UDP. After receiving frames later than the requested restart time, the client sends a second PLAY. In GStreamer 1.26, pre-PLAY runs before transport completion and seek, and the seek fails if the media is already in an error state. [GStreamer RTSP PLAY handler](https://github.com/GStreamer/gstreamer/blob/1.26/subprojects/gst-rtsp-server/gst/rtsp-server/rtsp-client.c#L1834)

## Goals / Non-Goals

**Goals**

- Reposition the archive media within the established session and preserve the transport selected by each SETUP.
- Keep media timing, RTP discontinuity, and the RTSP success response tied to the same replacement segment.

**Non-Goals**

- Reverse playback, delivery without rate control, and new behavior for PLAY without `Immediate: yes`.
- Changes to live streaming, legacy replay mounts, SOAP capabilities, or persisted archive data.

## Decisions

### Validate the range before changing playback

Recognize `Immediate: yes` in the archive request path and use the RTSP session media state to identify a replacement of an active PLAY. Reuse the current clock-range parsing, scale constraints and coverage intersection against a fresh archive snapshot. Keep the selected UTC start, resolved stop, pipeline range and CSeq together as the playback parameters. A rejected request leaves the active playback parameters intact. Preserve the existing contiguous-fragment snapshot and real-time pacing for replacement PLAY.

### Seek within the prepared media

Keep the GStreamer PLAY handler responsible for RTSP session and response handling. Use a forced flushing seek on the existing archive media for an accepted replacement. A flush discards queued old data and forces a new segment even when two clock requests map to the same NPT range. Use GStreamer's PLAY mode hook with `GST_SEEK_FLAG_FLUSH` if needed to force the seek, preserving the parent ONVIF client's behavior for other requests. The transport must remain negotiated, and successful seek and preroll must precede the generation of RTP-Info. [GStreamer PLAY mode hook](https://gstreamer.freedesktop.org/documentation/gst-rtsp-server/rtsp-client.html#GstRTSPClientClass) · [GStreamer seek implementation](https://github.com/GStreamer/gstreamer/blob/1.26/subprojects/gst-rtsp-server/gst/rtsp-server/rtsp-media.c#L2973)

Start implementation by recording the failing GStreamer stage for the video-only SETUP case and comparing it with all tracks set up. If the running-state seek cannot preroll with only a subset of tracks attached, correct the archive media's branch or state handling so only negotiated tracks determine transport readiness. Keep preparation, flush and restart within the archive media lifecycle. A client PAUSE, reconnection or alternative URI would change the protocol exchange required by the test.

### Apply timing at the replacement segment boundary

Stage a coherent set of playback parameters per media instance. Consume it on the new downstream SEGMENT for each track and update the existing timestamp element with the corresponding NTP offset, low CSeq byte and one-shot discontinuity. Reset the metadata source position through the same seek. Flush or gate the output so the timestamp update applies to new buffers and old buffers cannot be relabelled. Retain the negotiated RTP senders and verify that the generated RTP-Info agrees with the replacement packets. On a pipeline error, clear pending state and follow the existing RTSP error and cleanup path.

### Protocol references

- ONVIF Streaming 26.06 §§6.3, 6.4, 6.5.1 and 6.10 govern the RTP replay extension, feature tag, UTC range and immediate switch. [Streaming 26.06](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf)
- Replay Control 21.12 §5.1 and the pinned June 2026 WSDL and schema bundle govern the existing SOAP entry point. The RTSP header and RTP extension are validated on the wire. [Replay Control 21.12](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf) · [Repository contract references for replay.wsdl, onvif.xsd and common.xsd](../../../../docs/NVR_PROTOCOL.md)

## Risks / Trade-offs

- A seek can expose an inactive branch or pipeline preroll problem when only Video is set up. Exercise that topology first, then repeat with all tracks negotiated.
- UDP can deliver packets sent before the switch after the RTSP reply. The test should track the boundary using the new CSeq byte, RTP-Info, sequence ordering and archive time. Interleaved testing needs to observe media around the reply because the current RTSP helper discards frames encountered while reading the response.
- A repeated range and a jump backwards in archive time can look like stale playback when examining RTP timestamps alone. Check the first new packet's discontinuity flag and compare the NTP time to the actual selected archive point.

## Migration Plan

Deploy the rebuilt emulator with its existing configuration and archive. Roll back by restoring the prior executable or image.
