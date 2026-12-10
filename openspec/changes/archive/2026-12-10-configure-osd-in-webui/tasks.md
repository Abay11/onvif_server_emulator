# Tasks

## 1. Shared options and catalog writes

- [x] 1.1 Share the OSD option values used by Media2 and the WebUI, including asset availability, placement, text subtypes, style and capacity. Run the existing Media2 OSD smoke test against the pinned 26.06 schema cache to verify the XML and fault contract.
- [x] 1.2 Add source-scoped catalog reads and revision-checked mutations with the existing save-before-publish behavior. Extend `osd_catalog_tests.cpp` to cover stale writes after SOAP-style mutations, source isolation, limits, and unchanged snapshots and revisions after persistence failure.

## 2. Administration API

- [x] 2.1 Register guarded `GET` and `POST /admin/api/osd` handlers using the active media manager and shared catalog. Document their payloads, errors, authentication and active-topology scope in `docs/WEB_UI.md`.
- [x] 2.2 Extend the OSD smoke fixture on a disposable configuration to verify API list/options and create/update/delete, administrator session enforcement with SOAP authentication disabled, same-origin writes, stale or mismatched tokens, unsupported values, capacity, and storage failure. Assert the corresponding SOAP reads and persisted catalog contents.

## 3. NVR Channels editor

- [x] 3.1 Embed the Live video OSD panel on NVR Channels with channel and source selection, affected profiles, overlay listing, capacity and create/edit/delete controls. Verify in the browser with a multichannel fixture, shared and unused source configurations, and pending topology changes.
- [x] 3.2 Implement controls for every supported text subtype and style, all positions, ordered dynamic fields, and installed images. Verify in the browser that existing values round-trip, fractional RGB and custom coordinates keep their precision, dynamic fields can be cleared, and Image is unavailable with an empty asset catalog.
- [x] 3.3 Integrate draft and error handling with the page's navigation, reload, and selection changes. Verify that cancellation and conflicts preserve edits and that a successful save clears the OSD draft while preserving independent topology edits. Document the workflow in `docs/WEB_UI.md` and cross-link it from `docs/MEDIA2_OSD.md`.

## 4. End-to-end validation

- [x] 4.1 Exercise WebUI and SOAP changes in both directions on the same tokens, then restart a disposable emulator to verify saved overlays and a saved empty catalog. Extend the live JPEG smoke check to confirm that a WebUI write changes subsequent frames in existing RTSP sessions sharing the selected source while an independent source remains isolated.
- [x] 4.2 Build the source with the documented WSL development workflow and run CTest, the Media2 OSD and live JPEG smoke checks, the Chromium browser checks, and `python3 unit_tests/network_smoke.py` against a running emulator with the documented default service settings and an environment-appropriate test address. Record commands and any validation limits.
