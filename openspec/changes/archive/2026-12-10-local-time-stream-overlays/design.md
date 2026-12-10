# Design

## Context

`rtsp/OsdRenderer.cpp` uses `gmtime_r` on wall-clock time in the live compositor shared by profile streams, the synthetic producer pool, and manual aliases. The archive video branch in `rtsp/ArchiveReplay.cpp` draws a GStreamer `timeoverlay` before JPEG encoding. The RTP timestamp element runs after JPEG payloading. `ReplayRange` selects an archive point and stages its NTP offset and PLAY CSeq in per-media state. The timestamp branch takes up the pending position at flush-stop and applies the offset on the new segment. Normal server startup supplies an archive and advertises replay through `/onvif/replay/<token>`.

## Goals / Non-Goals

**Goals**

- Convert absolute instants to local calendar values at the rendering boundary.
- Tie each replay frame and its RTP timestamp to the same committed seek segment, including the first frame after a flush.

**Non-Goals**

- Replay styling controls, Device clock operations, and the archive-free fallback factory at `/Recording0`.

## Decisions

### Use the emulator process's local time zone

Use thread-safe local time conversion for both paths. The process inherits its zone from the Linux environment it runs in, including `TZ` when supplied or the system zone visible inside its container. Use the rules in effect at the instant being displayed so archived frames use the historical offset. Keep the existing live format selection for `Date`, `Time`, and `DateAndTime`. Give playback a fixed, readable `yyyy-MM-dd HH:mm:ss` display. This choice needs no timezone field in the OSD catalog or input from the RTSP client.

### Use one archive timeline per replay video branch

Replace the archive timer with a pre-encode compositor. Reuse Cairo and Pango already available for live video where that helps, with a built-in style and a cached text surface refreshed when the local date or second changes. Keep the timing and renderer state attached to the replay media and its video branch, independent of the live catalog, PTZ state, and producer pool.

Capture the active archive offset and the video TIME segment at the flushing seek boundary. Use each raw frame's presentation timestamp and the same segment-to-time mapping used by `rtponviftimestamp` to derive the absolute NTP instant. Feed the downstream timestamp path from the same committed segment position. Preserve the frame timestamp through the overlay and JPEG path so the first RTP fragment describes that same instant. Bind the callbacks to their branch and keep the active segment until its successor is committed. A rejected range leaves the active position intact. Render a label only after a valid positioned frame is available.

The RTP extension is assembled after video has been encoded. Deriving its timestamp before encoding avoids packet inspection or feedback between the payloader and renderer. The expected per-frame value is the whole UTC second from the wire timestamp converted to local date and time. The fractional NTP field remains available to clients. [GStreamer RTP timestamp element](https://gstreamer.freedesktop.org/documentation/rtponvif/rtponviftimestamp.html)

### Preserve the existing protocol contract

Replay continues to use UTC clock ranges, the selected synchronization point, and the existing NTP time, CSeq, and discontinuity signaling. The burned-in label is emulator presentation. The live change affects the rendered text for existing Media2 OSD types. The reference document and schema versions for the existing SOAP entry points are recorded in the protocol and OSD guides. [ONVIF Streaming 26.06 §§6.3, 6.5 and 6.6.3](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf#page=28) · [ONVIF Media2 26.06 §5.9](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf#page=26) · [Replay WSDL and schema references](../../../docs/NVR_PROTOCOL.md) · [Media2 WSDL and schema references](../../../docs/MEDIA2_OSD.md)

## Risks / Trade-offs

- One-frame timing error on seek → Compare the first complete JPEG identified by RTP-Info and the new PLAY CSeq with its own extension. Repeat the test for later frames, a second seek, and a rejected range.
- Different time zones on the container and client → Document the process zone and test with an explicit zone that crosses a local date boundary. Include a historical offset check in a zone with daylight saving rules.
- Extra raw video composition work → Cache the text surface per displayed second and verify default JPEG replay caps and pacing through interleaved TCP and UDP.

## Migration Plan

Deploy the rebuilt emulator with its existing live OSD catalog and recording archive. Where the deployment needs a specific local zone, supply it in the emulator process environment and restart the process. Rolling back uses the previous binary with the same stored files.
