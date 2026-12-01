# Design

## Context

`Server.cpp` uses the first AudioEncoder for the manual RTSP mounts. The profile path through `MetadataConfiguration` checks whether AudioSource and AudioEncoder are attached but hands only the encoder to `ConfigureChannelProfile`. That path uses a test tone regardless of which AudioSource is selected. Its audio factory, SOAP serializers and configuration option arrays independently interpret codec settings. The bundled G.726 option list includes unsupported rates and omits 40 kbps. RTSP mount replacement currently preserves prepared media for existing sessions.

## Goals / Non-Goals

- Use one validated active audio model for configuration, readback and packet generation.
- Apply audio changes at runtime under the current channel topology. Topology changes continue through the existing restart workflow.
- Preserve the existing manual alias contract, the receive backchannel and recording/replay interfaces. Physical capture-device management and per-source file assignment are outside the live audio prototype.

## Decisions

### Resolve the effective source and encoder together

Resolve the profile's channel, AudioSource configuration, physical ONVIF SourceToken and AudioEncoder configuration from one active catalog snapshot. Pass an immutable effective audio description into the channel RTSP factory independently of metadata. Preserve the existing incomplete-profile fault rules and support audio-only profiles. Model ONVIF inputs as deterministic synthetic sources with a distinguishable stable signal per source in the emulator. Keep existing manual aliases and their file audio behavior. This makes source switching observable without host audio devices and preserves the existing input model.

### Assign a stable encoder token to each wire variant

Define separate channel-owned configurations for RFC 3551 G.726 and G.726 AAL2. Use the same model for PCMU and PCMA so legacy Media clients can select either law through a standard configuration token. Preserve existing independent encoder entries and shared references. Supply missing variants in each eligible channel and allow multiple configurations of the same variant when profiles need independent bitrate settings. Both G.726 configurations support all four bitrates. Use one runtime table for validation, options, UI labels and pipeline selection.

| Effective mode | Bitrate in kbps | SDP encoding | RTP payload type |
| --- | --- | --- | --- |
| G.711 μ-law | 64 | `PCMU` | 0 |
| G.711 A-law | 64 | `PCMA` | 8 |
| G.726 RFC 3551 packing | 16, 24, 32, 40 | `G726-<kbps>` | Dynamic |
| G.726 AAL2 packing | 16, 24, 32, 40 | `AAL2-G726-<kbps>` | Dynamic |

All requested modes use an 8000 Hz mono clock. Persist the wire variant in the internal configuration record bound to the token. Use default display names that identify the variant, such as `G.726 (RFC 3551)` and `G.726 (AAL2)`. Keep `Name` editable as a display label. Renaming or duplicating a name leaves the wire variant tied to its token. For existing entries with only `G711` or `G726`, default to PCMU or RFC 3551 packing respectively and keep the configured valid bitrate. Preserve working pre-existing codecs such as a verified AAC path and offer options only for demonstrated, applicable modes. Reject unsupported tuples rather than silently selecting a replacement.

### Project the same settings onto both SOAP contracts

- Both services serialize `Encoding=G726` and the current bitrate for both G.726 variants. Legacy Media serializes `G711` for both laws. Media2 retains `PCMU` and `PCMA`. Use the same configuration tokens and names across both services. The SOAP model uses standard configuration fields. Document the emulator's token-selected AAL2 behavior because ONVIF's generic G726 name and the standard options structure lack a packing selector. The exact wire encoding appears in RTSP SDP.
- Clients discover candidates with Media `GetCompatibleAudioEncoderConfigurations` or Media2 `GetAudioEncoderConfigurations` filtered by profile. They switch by attaching a compatible token with Media `AddAudioEncoderConfiguration` or Media2 `AddConfiguration` with type `AudioEncoder`. These operations replace the existing reference in one request. The active profile reference is visible through both services.
- `SetAudioEncoderConfiguration` updates supported fields such as bitrate and name on the selected token. The token's wire variant is fixed. An incompatible Encoding or bitrate receives the applicable configuration fault. Options for a configuration token describe its allowed rates. Broader option queries report the union of compatible standard tuples, coalescing identical rows. The configuration list provides the distinguishable names and tokens.
- Serialize each service's required sequence and fields, including legacy Multicast and SessionTimeout and Media2's optional Multicast. Preserve supported values, use schema-valid disabled defaults where needed, and fault on unsupported transport settings using the operation's contract. Parse legacy `ForcePersistence` as required and treat it as true for the pinned contract. Persist Media2 and WebUI changes.
- Reuse the existing role policy and attachment validation. Set updates existing configurations, and profile association remains the job of the applicable Add/Remove operation. Device-managed identity and UseCount come from the active model. Build options from the same admissible settings as Set and use the schema and documented faults when selectors have no compatible result.

### Commit audio mutations through the shared catalog

Have SOAP and the authenticated NVR Channels live selector use one manager mutation path. Validate the candidate and affected factories before publishing. Serialize disk updates with the topology editor and other catalog mutations. Persist the change atomically to the matching channel entry, then publish the same revision to profile reads and live mount selection before returning success. Merge encoder field changes and profile reference changes into the latest saved channel document while preserving pending topology edits. A missing or incompatible destination entry is a conflict. Treat concurrent stale WebUI edits as conflicts and refresh the active revision after successful saves. The dropdown selects a compatible configuration token for the current profile and displays its current bitrate. An explicit bitrate edit persists together with the attachment change when submitted in the same save. Show which other profiles reference the target token and will inherit that bitrate edit. Keep the live audio controls separate from the topology draft so each can be saved independently.

### Match packet bytes to SDP and renew the affected sessions

Build G.711 branches with the matching law encoder and payloader. For G.726 set the encoder bitrate explicitly in bits per second and negotiate the exact RTP encoding name. Check the target encoder's native packing and the payloader's actual negotiated behavior. In particular, `rtpg726pay` defaults `force-aal2` to true for compatibility, so the property alone is insufficient to establish the output name and wire layout. Configure or adapt the payloader path as needed to produce the verified pair of caps and bytes. Use a collision-free dynamic payload type within the presentation and preserve existing track numbering and backchannel roles.

Diff effective forward audio at each affected profile URI. Install the replacement factory at the same stable mount and retire superseded per-profile media on the RTSP GLib context. Keep the existing negotiated payload mapping until retirement. Remove stale session media and release their transports, letting normal RTP shutdown send RTCP BYE where applicable. A fresh DESCRIBE, SETUP and PLAY negotiate the current generation. Track the mount generation at media creation and handle clients caught between DESCRIBE and SETUP so a stale description cannot establish playback under a new mapping. Scope retirement to the affected session media, including on shared RTSP connections and shared video producers. Retiring sessions and accepting fresh negotiation implements the ONVIF option to stop affected streams and leaves reconnect timing to the RTSP client. The design uses RTSP 1.0 and requires no client support for server-driven in-session SDP updates.

## Risks / Trade-offs

- Matching codec names can mask incorrect wire packing. Check independent decodes and known codeword vectors for all rates, including non-octet-aligned 24 and 40 kbps samples.
- Clients vary in their reconnect behavior. Verify explicit re-negotiation works on the stable URI and document how to reconnect clients that stop on stream termination.
- Catalog publication and RTSP activation can race with DESCRIBE or disconnect. Keep immutable generation snapshots, preflight before persistence, and run mount replacement and resource cleanup under the RTSP lifecycle. Check retry, failed save, stale draft and unrelated live session behavior.

## Migration Plan

Load existing supported catalog entries with stable tokens and profile references. Materialize missing variant entries with stable, collision-safe tokens and descriptive default names. Keep video-only channels free of forward encoders. Replace static audio option templates with derived options and align the bundled catalog, JSON schemas and fixtures. Retain the original configuration when testing an older binary because it may require the older Encoding spelling.

## Protocol References

- Use the repository's [pinned ONVIF June 2026 baseline](../../../docs/NVR_PROTOCOL.md) at commit `68ee1b540a40f848c9599eba2c55b87547c588d6`. The applicable documents are Media 24.12 §§5.7–5.8, Media2 26.06 §§5.2–5.4 and Streaming 26.06 §5. Validate against the release's `wsdl/ver10/media/wsdl/media.wsdl`, `wsdl/ver20/media/wsdl/media.wsdl`, and `wsdl/ver10/schema/onvif.xsd` including `common.xsd` and the WSDL/XSD imports. [Pinned release](https://github.com/onvif/specs/tree/68ee1b540a40f848c9599eba2c55b87547c588d6)
- RTP profile and G.726 bit order, media registrations and SDP mapping. [RFC 3551 §§4.5.4, 4.5.14 and 6](https://www.rfc-editor.org/rfc/rfc3551.html), [RFC 4856](https://www.rfc-editor.org/rfc/rfc4856.html), [IANA audio media types](https://www.iana.org/assignments/media-types/media-types.xhtml#audio), [RFC 8866 §6.6](https://www.rfc-editor.org/rfc/rfc8866.html)
- RTSP 1.0 negotiation and connection behavior, RTP session shutdown, and supported payloader caps. [RFC 2326 §10 and Appendix C](https://www.rfc-editor.org/rfc/rfc2326.html), [RFC 3550 §6.3.7](https://www.rfc-editor.org/rfc/rfc3550.html), [GStreamer rtpg726pay](https://gstreamer.freedesktop.org/documentation/rtp/rtpg726pay.html)
