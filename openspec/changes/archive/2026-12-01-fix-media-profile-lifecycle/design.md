# Design

## Context

Media and Media2 already use the same `MediaProfilesManager`. Media2 exposes profile creation and deletion, and Media uses the shared manager for reads and attachments. With channel topology enabled, the active catalog is projected from `channels.config`. New profiles without attachments persist under `unassignedProfiles` and are assigned to a channel on the first attachment. Legacy installations use `media_profiles.config`.

## Goals / Non-Goals

Keep profile tokens, configuration identities, channel ownership, and audio settings consistent across both SOAP services. Preserve the existing channel topology and RTP variant model. AAC-specific tests and codec support are outside this change.

## Decisions

### Keep one profile inventory and configuration catalog

Add the Media handlers as adapters over the shared manager. Give creation an optional requested token and return the identity of the committed profile from the manager. Check token uniqueness and capacity under the same lock as insertion and persistence, including unassigned profiles and tokens created through Media2. Reuse the current persistence merge and rollback behavior for both topology and legacy layouts. Test concurrent duplicate and last-slot creation, and ensure a rejected write cannot publish a partial profile or alter the saved topology.

Media creation accepts `Name` followed by optional `Token` and returns `trt:Profile` with no configurations. Media2 retains `Name` and optional configuration references and returns `tr2:Token`. Media deletion takes `ProfileToken`, while Media2 takes `Token`. Use `ACTUATE` and map the common faults to their service-defined SOAP forms. Differences in encodings and field names continue to be handled in each SOAP adapter so the catalog retains a single effective value for each setting. A split inventory would introduce distinct token and use-count semantics for clients of the same device. The protocol differences identified here can be handled by the adapters.

### Advertise and enforce one profile capacity

Use the existing Media2 `ProfileCapabilities.MaximumNumberOfProfiles` setting as the shared configured capacity. At initialization, clamp the effective capacity upward to the number of loaded profiles if an existing installation exceeds its configured capacity. Keep it stable while the active topology runs. Advertise the effective value in the service capability schema of each endpoint and enforce it on both SOAP creation paths. The bundled configuration permits a temporary profile alongside its two existing profiles. Keep per-video-source profile options distinct from the device-wide lifecycle limit.

### Apply and read back audio settings from the common catalog

Keep the first-attachment ownership rule and operation-specific compatibility checks. Derive `UseCount` from the persisted logical profile references. Use the existing profile and RTSP refresh path after a committed mutation. Empty profiles and profiles in an incomplete attachment state remain available to SOAP configuration calls. Check that deleting a live profile removes its route and leaves unrelated routes available.

### Verify encoder options by selector scope

The model selects the wire format by attaching a stable variant token. When an options request supplies only a profile token and the profile has an audio encoder, both services return the settings that Set can apply to that attached token. A profile without an audio encoder returns options from the compatible catalog. An explicit configuration token selects that encoder and, if a profile is supplied, checks its compatibility with the profile. A request without selectors returns device-wide options.

The Media test MEDIA-3-1-21 requests options by profile after attaching a G.711 encoder, then applies an advertised setting to that encoder. Scoping that request to the attached token prevents it from selecting a G.726 setting for G.711. Clients discover alternative tokens through the compatible configuration queries and switch codecs or G.726 packing by attachment. Set can change settings within a token's variant.

## Risks / Trade-offs

- A fixed capacity taken directly from the bundled Media2 setting can underreport larger existing NVRs. The startup clamp preserves existing profiles and keeps capability readback consistent with enforcement.
- A topology draft can conflict with a live SOAP write. Preserve the existing conflict detection and verify readback through both APIs after a rejected write.
- The default fixture has one audio source configuration. Use two compatible same-channel source configurations to exercise replacement and use-count changes.

## Migration Plan

Reuse the existing profile storage formats, tokens, and channel assignments. Verify startup with both configuration layouts and exercise persistence using copies.

## Protocol References

- [Project protocol baseline](../../../docs/NVR_PROTOCOL.md) pins the June 2026 ONVIF release, its Media and Media2 WSDLs, and common `onvif.xsd` and `common.xsd` schemas.
- [Media 24.12](https://www.onvif.org/specs/srv/media/ONVIF-Media-Service-Spec.pdf) §5.2 defines profile methods and §5.8 defines encoder options and Set behavior.
- [Media2 26.06](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf) §5.1 defines Media2 profile methods and §5.2 defines the common configuration fields.
