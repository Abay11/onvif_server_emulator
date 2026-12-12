# Design

## Context

`LineDetectorEventGenerator` advances a source-specific synthetic trajectory on each configured timer tick or manual trigger. `AnalyticsRules::SampleObject` publishes that observation and evaluates Line Detector, Line Counting, and Field Detector rules. The live RTSP bridge already polls `scene::Buffer` every 100 ms and applies the profile's analytics configuration and module selection. See [the proposal](proposal.md) and [the analytics delta](specs/nvr-channel-analytics/spec.md).

## Goals / Non-Goals

- Share one synthetic trajectory and object identity between intermediate observations and rule samples.
- Keep the work within live scene simulation. Recorded replay and video-derived analytics are outside this change.

## Decisions

### Sample the same trajectory on two schedules

Add a steady-clock 200 ms scene timer to the per-source line simulator on the EventSource worker. Tie it to the generator's start and stop lifecycle and cancel it before shutdown releases generator dependencies. Keep the existing event timer and manual trigger as the only points that advance rule waypoints and evaluate rules. The event timer continues to honor global and per-source detector intervals, with the current enablement and automatic notification gates.

Interpolate the synthetic position between rule waypoints using the elapsed time in the current segment. Begin with a moving segment leading to the existing first rule waypoint so a newly started stream can show movement before the first rule tick. Keep the waypoint order and its existing pauses at the ends. A manual trigger immediately samples the next waypoint using the existing path, and interpolation resumes from that observation. An interval change reanchors interpolation at the current position and uses the rescheduled rule deadline. Skip missed scene ticks if the worker is delayed.

Lowering the existing Line Detector timeout would evaluate the shared rules more often and could accelerate crossings, count changes, and field transitions. Raising the RTSP bridge polling rate would still leave it reading the same observations.

### Publish intermediate samples through the existing scene buffer

Extract the tracker publication logic shared by the scene-only path and `SampleObject`. Use the same input ID, active per-source analytics configurations, current tracker settings, and scene buffer for both paths. The scene-only path publishes geometry with its observation UTC without draining pending notifications or touching rule histories. A rule sample publishes once and uses that observation's assigned scene ObjectId and UTC for the corresponding line-crossing notification. The single EventSource worker serializes scene ticks, rule ticks, and manual commands.

### Use the existing ONVIF metadata contract

Use the repository's pinned ONVIF 24.12 release set at `d7f3684501c4a6d58f879e72e1e3322c120f95e6`. Analytics §§5.2.1, 5.2.2, 5.3.2 and 5.3.4 cover frame time, coordinate space, object identity, and shape. Keep `tt:Frame` with its module `Source`, sample `UtcTime`, and the existing normalized `tt:BoundingBox` and `tt:CenterOfGravity` in schema order. The 200 ms interval is emulator policy. The documented synthetic timing limitation still applies because the observation describes a simulated trajectory and uses the simulator clock rather than the timestamp of an analyzed video frame. [ONVIF Analytics 24.12](https://www.onvif.org/specs/2412/ONVIF-Analytics-Service-Spec-v2412.pdf)

The release's `doc/Streaming.xml` defines RTP metadata transport. `wsdl/ver10/schema/metadatastream.xsd`, its imported `onvif.xsd` and `common.xsd`, and Analytics WSDL 20.12 at `wsdl/ver20/analytics/wsdl/analytics.wsdl` cover the metadata types and existing `GetSupportedMetadata` interface. Keep their existing schema and SOAP behavior. [Pinned release](https://github.com/onvif/specs/tree/d7f3684501c4a6d58f879e72e1e3322c120f95e6)

## Risks / Trade-offs

- Faster production shortens the history available in the shared bounded scene buffer, especially across many configurations. Exercise the existing latest-per-module snapshot recovery and backpressure with a slow reader and mixed modules.
- Receiver arrival times vary with scheduling and RTP delivery. Check the nominal 200 ms timer with controlled time and allow jitter in the live test. Inspect frame timestamps and geometry to distinguish fresh observations from repeated snapshots.
- A manual trigger or timer reconfiguration can coincide with a scene callback. Serialize updates on the event worker, keep the same track ID, and exercise both transitions in tests.

## Migration Plan

Set `Analytics=true` on both shipped metadata entries in `channels.config` and `media_profiles.config`. The shipped channel catalog already associates its main profile with `MetadataToken0` and `AnalyticsConfig_0`, so a fresh startup exposes scene frames through that profile's RTSP metadata track.

Deploy or roll back with the emulator binary. Existing event and analytics configuration files remain compatible.
