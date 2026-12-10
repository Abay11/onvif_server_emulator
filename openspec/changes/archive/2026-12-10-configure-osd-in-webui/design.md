# Design

## Context

NVR Channels already places a live audio panel alongside the topology editor. The panel reads active media settings, while edits to the saved topology take effect after restart. Media2 OSD handlers resolve video source configuration tokens through the media profile manager and commit through `osd::Catalog`. The catalog publishes an immutable snapshot after persistence, and RTSP compositors use it in the context of each live profile. The existing [Media2 OSD documentation](../../../docs/MEDIA2_OSD.md) records the Media2 26.06 specification, pinned WSDL and imported XSDs, supported values, and emulator extensions.

## Goals / Non-Goals

- **Goals** — Share Media2 options, validation, durable writes, and live rendering with a source-scoped administration panel. Preserve settings across WebUI and SOAP round trips, including precision and ordered fields.
- **Scope boundaries** — The editor covers persistent live overlays and selection of installed PNGs. The existing deployment process owns asset installation.

## Decisions

### Put Live video OSD on NVR Channels

Place the panel in `web/pages/channels.html` beside Live audio and give it its own embedded script and form state. Read the channel and source inventory from the active media manager under its lock. Group `VideoSource` configurations by active channel ownership, show the configuration's name and token, and show active video-capable profiles that reference it. Include a configuration with no current profile attachment, since Media2 accepts it. Refresh the panel independently of the topology draft. A standalone sidebar route would add navigation for a setting that shares its scope with other channel controls.

Keep pending topology and OSD drafts independently. Plug the OSD draft into the page's navigation and reload protection, and confirm selection changes that would discard it. After a successful write, reload the selected source's committed rows and options. On conflict, keep the draft available while the administrator loads and reviews current values before resubmitting. Ignore late responses for outdated selections.

### Use the shared OSD catalog through guarded JSON handlers

Follow the live audio administration route pattern with `GET` and `POST` under `/admin/api/osd`. GET returns the active choices and, for a selected source, its current overlays, applicable options, capacity usage, and an opaque revision. POST carries a create, update, or delete action, the selected source token and revision, and the OSD token for updates or deletes. Use the existing administration session guard and the same-origin JSON convention with `X-ONVIF-Admin: osd`. Use the source and overlay tokens for targeting throughout.

Factor out the option values consumed by both Media2 and the WebUI so the serializers preserve their respective XML and JSON contracts. Use native JSON arrays for ordered fields and empty lists. Preserve finite fractional RGB and Custom position values across an edit. Send the selected Plain fields explicitly, including an empty array when the administrator clears them. Pass installed image IDs through the shared catalog, which continues to map those IDs to advertised Media2 URIs. The browser uses labels from the catalog and renders overlay content as text. Calling SOAP from the browser would require a separate SOAP authentication and message handling path. Editing config files directly would bypass the catalog's validation and publication.

### Make revision checks and writes atomic

Read the selected source's rows and revision together. Check the source, target ownership, and expected revision in the write path using the existing lock order of media manager before catalog. Use a catalog-owned per-source revision scoped to the running instance, advancing it on every successful commit affecting that source, including SOAP commits. Keep the revision check, candidate validation, persistence, and publication in the same catalog critical section. RTSP continues reading immutable snapshots. A browser-only revision would miss SOAP changes.

Return actionable errors for invalid fields, missing or mismatched tokens, exhausted capacity, stale revisions, and persistence failure. Use a distinct persistence error internally so WebUI can return the existing storage failure status while the SOAP adapter continues to emit its current fault. Keep the original application state and draft when a write fails.

## Risks / Trade-offs

- A topology draft can show channels unavailable at runtime. Label the OSD selectors as active settings and derive them exclusively from running state.
- Profiles sharing a source configuration may render dynamic stream and PTZ values differently. Show which profiles share the edit and leave sample resolution to the existing per-profile renderer.
- Browser controls can round fractional values or conflate omitted dynamic fields with clearing them. Test unchanged fractional values and explicit field reordering and clearing across SOAP and WebUI.

## Migration Plan

Deploy the rebuilt executable with the existing configuration directory. The persisted `osd_state.json` format and `osd.config` startup behavior support both upgrade and rollback to the Media2 OSD build.
