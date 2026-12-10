# Design

## Context

`Media2Service` currently reads the OSD capability from static configuration. It has no OSD handlers. `Server::ConfigureChannelProfile` receives the live profile through the metadata profile refresh hook. `RtspServer.cpp` uses an elapsed timer in the synthetic and file-backed live paths and in the manual aliases. The synthetic video producer pool currently keys sharing by the pipeline launch string. The bundled profiles use one video source configuration and one PTZ node. See [the proposal](proposal.md).

## Goals / Non-Goals

**Goals**

- Keep SOAP readback, persisted state and rendered frames consistent through a single committed catalog.
- Keep live session and track lifetimes independent of OSD updates.
- Resolve display context from the active media topology and the existing PTZ controller.

**Non-Goals**

- Media1 OSD operations, replay OSD changes, snapshot rendering, and an OSD administration UI.
- ONVIF image upload and temporary plain text. Advertise `TemporaryOSDText=false` for this change.

## Decisions

### Pin the June 2026 ONVIF contract

Implement Media2 §5.9 and its capability signaling in §5.14 using the same June 2026 release as `docs/NVR_PROTOCOL.md`. The WSDL supplies the wire names, SOAP actions, element order and response structure. In particular, `GetOSDsResponse` carries repeated `tr2:OSDs` elements. The service specification supplies behavior, faults and access classes. The WSDL imports shared ONVIF types from `onvif.xsd`, which declares version 25.12 in this release and includes `common.xsd`. Resolve its external namespace imports with the repository's contract tooling. [Media2 26.06](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf#page=26) · [Media2 WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver20/media/wsdl/media.wsdl) · [Shared XSD](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd) · [Common XSD](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/common.xsd)

Use the existing XML, authorization and SOAP fault helpers. Apply `READ_MEDIA` to `GetOSDs` and `GetOSDOptions`, and `ACTUATE` to mutations. Resolve the `OSDToken` selector first when supplied. Assign tokens on create and reject source reassignment on set. Verify operation-specific faults, including `NoConfig`, `MaxOSDs` and `ConfigModify`. Build Media2 capabilities once for both `GetServiceCapabilities` and Device `GetServices`. Generate options and validate requests from the same supported settings so capability advertisement follows the actual renderer.

### Commit a catalog keyed by video source configuration

Keep declarative seed and PNG asset settings in a schema-validated configuration and durable ONVIF mutations in a separate OSD state file. Persist a validated candidate through an atomic replacement before publishing a read-only snapshot for SOAP and video. Serialize mutations so concurrent callers cannot exceed capacity or overwrite one another's changes. Keep the saved catalog authoritative, including empty lists. Resolve source configuration tokens through the active media catalog. If a configuration disappears, exclude its orphaned references from live resolution and validate them on load without attaching them to a different source.

### Use standard OSD fields and documented text extensions

Use standard text, date/time, position and color fields. Represent custom positions in the ONVIF coordinate system with positive Y upward, relative to the source configuration window. Declare supported color spaces and transparency ranges together with their rendering rules. Supply a predictable default font from the development and runtime environments. Advertise supported family names and dynamic text fields only through a dedicated emulator XML namespace under the schema's text options and configuration extensions. Use standard `Plain` as the base text type, with explicit extension fields for dynamic content so ordinary `PlainText` remains literal. Updating a dynamic text OSD through a client that omits its extensions preserves its current dynamic settings and font family. An extension-aware client can explicitly clear the dynamic fields and set a static label.

Use a configured catalog of local PNGs with stable device image URIs. The renderer resolves an advertised URI to its configured asset. Expose one selectable bundled image whose artwork is owned by the project, with no image OSD seeded by default. Configuration can disable image support by providing an empty catalog. Omit `FormatsSupported` because these assets are installed locally. Bound asset bytes and dimensions, validate decoding, and cache decoded images.

### Resolve overlay text from the active stream context

Carry the video source configuration token, owning channel, profile, and resolved PTZ node from the profile refresh hook into live video. Derive one-based channel numbers from channel order and one-based stream numbers from the order of video-capable profiles within that channel, using tokens for identity and ignoring display names. Topology changes that reorder these lists can change the displayed numbers. The main and secondary bundled profiles resolve to streams 1 and 2. Bind the manual high and low aliases to those ordinal video profiles on the first video-capable channel, with the first video profile as fallback when only one exists. Keep the alias delivery format and use the selected profile for overlay context.

Use wall-clock time in UTC for date/time OSDs and document the timezone and format mapping. Sample PTZ through its existing snapshot so a frame's position and operation state agree. Show a running tour and its current spot through travel and dwell, then active independent preset recall, then generic axis movement. Coordinates remain visible when idle. Suppress the operation line when the node has no active operation and suppress both PTZ overlays when the profile has no PTZ association. Resolve preset and tour display identifiers from the controller's state. Sample on a bounded cadence and release the PTZ lock before formatting or drawing.

### Compose before encoding and keep encoded sharing conditional

Attach a renderer before JPEG encoding in the synthetic producer, file-backed pipeline and manual aliases. Use a single compositor for text and images, with Pango/Cairo as the planned renderer. Measure text and cache glyph layout, image surfaces and rendered overlays where the input allows. Use an opaque render context prepared from committed state. Keep file access, XML parsing and catalog mutations off the streaming callback. Fit or clip drawings to the negotiated frame dimensions and preserve the existing video caps and payload layout after composition.

Give the producer pool a sharing key covering input, encoding and effective OSD output. Include the relevant dynamic inputs, such as PTZ node and stream number when used. Keep subscriptions to shared video independent of producer identity. On an OSD update, regroup affected subscribers and switch each to a compatible running producer through the RTSP/GLib lifecycle. Prepare replacement producers before moving subscribers, preserve monotonic buffer timing, and retire a producer after it loses its last subscriber. Continue to share equivalent output, including profiles that differ only by audio or metadata. Each file-backed pipeline can refresh its renderer from the committed snapshot directly.

## Risks / Trade-offs

- Multiple stream-specific labels can increase the active JPEG encoder count. Keep sharing for equivalent output and exercise regrouping and disconnect behavior with multiple live clients.
- Different installed fonts can change text extents. Advertise available families, include a dependable default, and check visible frame regions rather than exact JPEG bytes.
- OSD changes may coincide with profile replacement or server shutdown. Use owned callback state, release catalog locks before entering RTSP or PTZ callbacks, and cancel queued refreshes before releasing their dependencies.

## Migration Plan

Install the OSD seed and local image settings alongside existing configurations. Older directories without seed settings or OSD state start with an empty OSD catalog. The first launch with bundled settings seeds defaults only when the OSD state file is absent. Treat a malformed saved file distinctly from a missing file and report the configuration error. On rollback, the older executable can use its existing configuration and pipeline while the OSD state file remains available for a later upgrade.
