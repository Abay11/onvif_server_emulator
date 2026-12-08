# Tasks

## 1. PullPoint request filters and delivery

- [x] 1.1 Add namespace-aware parsing and matching for Concrete and ConcreteSet at the Events request boundary. Cover exact paths, unions, inclusive subtrees, scoped prefix declarations, URI mismatches, malformed expressions and syntactically valid expressions without supported topics in the Event service tests.
- [x] 1.2 Pass the predicate into the subscription before its initial snapshot. Apply it to live publication, explicit synchronization and overflow recovery before enqueueing. Verify with EventSource and PullPoint tests that filtered and unfiltered subscriptions coexist, renewal preserves selection, excluded events use no queue capacity or pull limit, and excluded events leave pending pulls waiting.
- [x] 1.3 Return WSDL-defined SOAP faults without leaving a subscription behind. Align generated and configured static response advertisements with accepted dialects. Verify fault details and the discovery dialect list through SOAP tests and document the supported filter behavior in `docs/EVENT_DELIVERY.md`.

## 2. Recording notification payloads and lifecycle

- [x] 2.1 Update the recording, track and job configuration payload QNames in `RecordingEvents.cpp`. Extend existing event coverage to assert matching discovery descriptions, exact payload QName and cardinality, committed values, source tokens and absence of `PropertyOperation`. Validate representative XML using the pinned 26.06 contract and explicit payload type validation where the event wildcard is lax.
- [x] 2.2 Cover direct and implicit recording and track creation and deletion through filtered PullPoints with small message limits. Assert exact token sets, one matching lifecycle event per affected object and preservation of the existing `DeleteTrackData` description and event semantics.
- [x] 2.3 Extend the dynamic recording smoke scenarios to assert filtered job-state initialization, synchronization and an actual Active-to-Idle job configuration update. Verify independent job-configuration and job-state delivery, absence of duplicate configuration events on an equivalent retry, and absence of success events for rejected or failed persistence operations. Record the event contract references in `docs/NVR_PROTOCOL.md`.

## 3. Integration validation

- [x] 3.1 Build the source with the documented Linux development workflow in `BUILD.md`, using the `dev` container where available, and run `ctest --test-dir build --output-on-failure`. Report the actual commands and any environmental limits.
- [x] 3.2 Run `unit_tests/dynamic_recording_smoke.py` with the pinned 26.06 contract, then run `unit_tests/event_delivery_smoke.py` and `unit_tests/network_smoke.py` against a source-built server using disposable configuration and appropriate interfaces. Report SOAP, schema and network results.
