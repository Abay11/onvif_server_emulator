# Design

## Context

Replay Control and Device share `ReplayCapabilities()`. SOAP handlers run through the shared dispatcher, and the RTSP server owns a session pool with periodic cleanup on its client-control context. The same pool serves live and replay mounts. Archive recordings are mounted under `/onvif/replay/<token>`, and the legacy fallback uses `/Recording0`. See [the proposal](proposal.md) and [the spec delta](specs/nvr-embedded-recording/spec.md).

The SOAP contract comes from [Replay Control 21.12, §§5.2–5.5](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf), the [Replay WSDL with schema version 21.06](https://raw.githubusercontent.com/onvif/specs/development/wsdl/ver10/replay.wsdl), and its imported [ONVIF types XSD from the June 2026 set](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd). The Replay service document deprecates the SOAP timeout field while the WSDL operations and the schema field remain required. [ONVIF Streaming 26.06, §5.2.2.2](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf) and [RFC 2326, §12.37](https://www.rfc-editor.org/rfc/rfc2326#section-12.37) govern RTSP timeout signaling and inactivity handling.

## Goals / Non-Goals

- Use the existing HTTP and HTTPS service routes, SOAP authentication layer and RTSP transports.
- Keep the setting local to the running server so SOAP changes have immediate effect without a configuration file migration.

## Decisions

1. **Validate and serialize at the Replay SOAP boundary.** Register the getter with `READ_MEDIA` and the setter with `ACTUATE`. Reuse Replay's namespace-aware checks for the empty getter and validate the setter's required ordered elements by namespace URI and local name. Both operations use the Replay SOAP action URI prefix `http://www.onvif.org/ver10/replay/wsdl/` followed by the operation name. Use the existing SOAP response and fault helpers. Apply the Core faults for malformed requests and the Replay `Sender/InvalidArgVal/ConfigModify` fault for schema-valid values the emulator cannot apply. Account for the imported type's lax extension points while checking the required timeout's cardinality and rejecting unsupported configuration changes.
2. **Share one server-owned timeout value.** Store synchronized integer seconds, initialized to the RTSP default of 60. Parse and validate the entire setter before publishing a value. Accept equivalent fixed durations such as `PT1M30S` and `PT90.0S` when their exact value is a whole number of seconds. Check arithmetic for overflow and emit `PT<n>S` in the getter. Define the range once and use it in the validator and the shared capability builder. The ten-second floor gives clients time for keep-alives and the one-hour ceiling bounds idle resource retention. Restart restores `PT60S`.
3. **Snapshot the timeout when a replay session is established.** At the initial successful SETUP, use the resolved replay mount to classify the session, including the legacy mount and tunneled requests. Apply the snapshot to the individual GStreamer RTSP session before the first SETUP response is sent so the Session header and expiry use the same value. Use the native 60-second default when the Session header omits an explicit timeout. Keep the snapshot across later track SETUPs, and run expiry through the existing pool cleanup. Session ownership stays with the RTSP server and per-session work stays on its client-control context. See the [GStreamer RTSP session API](https://gstreamer.freedesktop.org/documentation/gst-rtsp-server/rtsp-session.html#gst_rtsp_session_set_timeout).

## Risks / Trade-offs

- A callback that runs after response construction can advertise the former timeout. Verify the first SETUP response as well as expiry against the GStreamer version in the development image.
- GStreamer's cleanup cadence can delay removal after the inactivity deadline. Exercise expiration with a bounded polling window and verify that qualifying RTSP requests and unicast RTCP receiver reports refresh an otherwise idle session.
- Because ReplayConfiguration's timeout is deprecated, this support targets clients that still use the SOAP operations. The proposed runtime setting resets on restart and applies on the next replay session.

## Migration Plan

Deploy the updated executable with the existing configuration directory. The running server starts at 60 seconds. Restoring the previous executable restores the previous Replay service behavior.
