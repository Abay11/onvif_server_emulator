# Tasks

## 1. Definition, source inventory, and persistence

- [x] 1.1 Add the optional custom detector collection to `event.config` and its bundled schema. Reuse the detector settings save path, full-document validation, and external revision checks. Use copied fixtures to verify that older configurations load, valid definitions survive restart, and stale or failed writes leave the file and active catalog intact.
- [x] 1.2 Implement per-field source choices and resolution from the channel, video source, analytics configuration, and rule inventory. Verify fixed and bound fields in the same event, duplicate rule names in different configurations, shared configurations, conflicting bindings, and the behavior after a referenced rule is removed through SOAP.
- [x] 1.3 Implement and test the four XSD type mappings, fixed values, numeric ranges, and allowed sets. Verify signed 32-bit limits, finite double parsing and round-trip output, equal and inverted bounds, one-item sets, empty and escaped strings, and field-level errors. Document the configuration shape and supported value rules in the existing detector administration guide.

## 2. Generation and ONVIF discovery

- [x] 2.1 Add custom detectors to the event worker's manual and automatic generation paths using the committed definitions and normal publication pipeline. Test timer changes, disable/delete, a manual run with automatic generation off, independent detector IDs, source routing, and the absence of property snapshots.
- [x] 2.2 Resolve selected and typed parent paths, validate WS-Topics extension rules, and share the committed topic inventory between discovery and filter validation. Verify namespace aliases, custom branches, topic collisions, malformed paths, final parents, and independent standard and custom definitions.
- [x] 2.3 Merge custom definitions into generated and configured-file `GetEventProperties` responses. Add the custom namespace location and definition, and declare the mutable topic set. Validate representative responses and notifications against the pinned June 2026 schemas where practical. Assert the exact topic and field QNames and XSD lexical values separately, including a configured template with alternate prefixes and nearby sibling topics.
- [x] 2.4 Use the committed topic paths for PullPoint acceptance and delivery. Exercise exact and subtree filters before and after topic creation, rename, and deletion, compare existing SOAP faults, and verify metadata routing for another channel. Document the discovery and transient event behavior in the existing event delivery guide.

## 3. Administrator WebUI

- [x] 3.1 Expose the custom detector catalog, source and topic choices, and create, update, delete, and run commands through the existing guarded detector API. Verify administrator access, request validation, stale edits, and field-specific failures in API tests.
- [x] 3.2 Build the custom detector editor in Detectors with existing topic selection and manual path entry, a resolved topic preview, repeatable Source and Data rows, and detector controls. Exercise create, edit, delete, and manual run in browser checks. Verify type-specific controls, invalid or missing source feedback, and draft preservation on refresh or failed save. Update the Detectors WebUI documentation with the editor workflow.

## 4. End-to-end verification

- [x] 4.1 Use the documented WSL Docker `dev` workflow with a source build, run `cmake --build build --parallel 2` and `ctest --test-dir build --output-on-failure`, and run the detector and event smoke checks plus `python3 unit_tests/network_smoke.py` against a running server with disposable configuration.
- [x] 4.2 In both discovery modes, create a detector from the WebUI, discover and subscribe to its topic, compare advertised field types with manual and automatic PullPoint notifications, and verify edit, disable, restart, and deletion. Check the same event through the journal and enabled RTSP event metadata, including source isolation.
