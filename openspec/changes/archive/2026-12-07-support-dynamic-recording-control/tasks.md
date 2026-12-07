# Tasks

## 1. Archive model and lifecycle

- [x] 1.1 Separate recordings, tracks, jobs and Receivers in the shared archive. Add versioned migration and Boost.Test fixtures proving that legacy tokens, templates, source descriptors, intervals and mode history survive save and restart.
- [x] 1.2 Implement atomic archive operations for recording and track creation, update, deletion and retention, including scoped token validation and cascades. Add archive tests for default tracks, immutable types, independent history, released slots, concurrent capacity checks and failed-save rollback.
- [x] 1.3 Add persistent job mode, priority and mapping, active-winner selection per track, and handoffs at a single UTC boundary. Test shared and disjoint mappings, state aggregation, handoffs on change or deletion, restart recovery and receiver ownership cleanup with an injected clock.
- [x] 1.4 Update architecture and migration documentation against the new archive layout and verify that the WebUI-supported legacy association and empty-archive startup behavior are described accurately.

## 2. Recording Control and Device SOAP

- [x] 2.1 Open the pinned WSDL and schema imports, confirm access classes, and implement SOAP recording and track mutations and reads. Add independent request/response cases for create, list, get, set, delete, operation actions, namespaces, empty response bodies within SOAP envelopes, malformed input, unknown tokens, limit faults and ACTUATE authorization.
- [x] 2.2 Implement job creation, configuration, deletion, mode and state serialization against the shared archive. Test deletion of an existing seeded job, returned configuration, cross-recording mapping rejection, Media Profile preemption and recovery, and supported aggregate states.
- [x] 2.3 Derive GetRecordingOptions, Recording GetServiceCapabilities, Device GetServices and legacy GetCapabilities values from the supported capacity and source model. Update the existing capability regression tests and verify equality of the two capability payloads, spare capacity before and after mutations, and enabled and disabled discovery behavior.
- [x] 2.4 Update Recording Control documentation with operations, faults, capacity policy and archival simulation behavior. Verify schema-valid representative requests, responses and faults against the pinned contract where practical.

## 3. Receiver and incoming RTSP

- [x] 3.1 Implement and register the Receiver SOAP service, configuration schema and Device discovery entries. Confirm the Receiver WSDL and imported types, then add SOAP cases for service discovery, receiver operations, connection modes, authorization and invalid configuration or references.
- [x] 3.2 Implement managed GStreamer RTSP connections with stream availability, revision checks, unicast UDP, direct interleaved RTSP/TCP, RTSP tunneled over HTTP/TCP, and shutdown. Test all three transports, connection loss, reconfiguration, reconnect and clean teardown with a controlled source.
- [x] 3.3 Connect Receiver auto-creation and job configuration, sharing and cleanup to the archive and effective state calculation. Verify the low-priority job becomes active, is preempted by a second job on the same Receiver, resumes after its deletion, and releases the auto-created Receiver when the last reference is removed.
- [x] 3.4 Document the Receiver endpoint, supported transports, connection events and source formats, and how incoming media relates to synthetic replay. Check capability values against the implemented settings and transport tests.

## 4. Search, Replay, administration and events

- [x] 4.1 Adapt Search and Replay to immutable track-level views and current token lifetimes. Add tests for partial track coverage, actual descriptors, source filtering, historical availability events, recordings without video, deleted tracks and recordings, and Search token snapshot behavior.
- [x] 4.2 Keep Recording Storage channel operations and state consistent with SOAP changes. Extend storage coverage to start, stop, fill, clear, and reattach a deleted channel-managed job without reviving deleted track history. Update the Recording Storage documentation with the channel association semantics.
- [x] 4.3 Wire Recording Control topic descriptors and post-commit notifications to the Event service. Test topic discovery, PullPoint payloads, state synchronization, successful lifecycle notifications and absence of success events after a failed mutation.
- [x] 4.4 Register Receiver ChangeState and ConnectionFailed topics and publish Receiver 26.06 §5.6 notifications. Test topic descriptions, PullPoint messages, revision handling, and credential-safe media URIs.

## 5. End-to-end verification

- [x] 5.1 Build the local checkout with the documented Docker dev target in WSL using a verified Docker context. Configure CMake with `-DENABLE_UNIT_TESTS=ON`, build with `cmake --build build --parallel 2`, and run `ctest --test-dir build --output-on-failure`. Record the commands and results.
- [x] 5.2 Run the storage and network smoke checks on a running local build with copied configurations. Exercise the six report scenarios as independent SOAP workflows, including both capability checks, full recording and track lifecycles, and both job priority sequences through cleanup. Verify the Receiver case over UDP, direct interleaved RTSP/TCP, and RTSP tunneled over HTTP/TCP, including Receiver events. Record environmental limits separately.
