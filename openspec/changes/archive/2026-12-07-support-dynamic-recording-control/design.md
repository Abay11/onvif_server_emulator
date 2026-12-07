# Design

## Context

`RecordingArchive::Entry` binds one channel, one recording token, one job token, one source snapshot, and one shared timeline. `RecordingTracks` derives tokens from that source. Search and Replay read the same entry, and the WebUI binds entries by channel. The archive already serializes writes with a mutex and publishes them after replacing the persisted file.

The two capability checks passed in the supplied report. Dynamic recording creation stops at the capability check because `DynamicRecordings` is false. Track configuration reaches `DeleteTrack` after options report no spare tracks. Both job-priority cases reach `DeleteRecordingJob` after options report no spare jobs. The three deletion requests fall through the shared dispatcher and receive an empty HTTP 400, which also lacks a SOAP content type. Both priority cases stop before a second job is created, so the report provides no evidence about later steps. The factory has no Receiver service and Device currently reports `ReceiverSource=false`.

## Goals and boundaries

Use the existing synthetic archive, including the continuous and randomized channel templates, and preserve the identities of existing channel recordings. Receiver connections supply stream availability and format information. Archived playback uses the emulator's synthetic media and reports the format actually synthesized. Remote media payloads are discarded after availability and format detection. Scheduling, event-triggered recording, external storage targets, export and encryption are outside this change.

## Decisions

### Archive state and migration

Store recordings by recording token with an optional channel-management association, tracks keyed by token with immutable type and independent timestamped source/format spans, and jobs keyed by job token with their own source mappings and mode history. Store Receivers and their job references in the same versioned archive transaction, including whether the Receiver was created automatically. Independent span and job identities allow overlapping jobs and selective track deletion while keeping the channel API stable.

Migrate each legacy entry to one recording, its existing job and the tracks derived from the saved source. Copy its descriptors, template, intervals and mode history using the current tokens. Preserve the channel association after job deletion. WebUI Start or Fill can reattach a channel-managed job on demand through the same capacity and validation paths. Keep one channel-managed recording per channel, and keep SOAP-created standalone recordings independent from that association. A standalone recording's descriptive Source belongs to its configuration. Job source changes record new history with the corresponding actual source snapshot.

Reuse the archive's atomic save and scheduler. Validate and persist each candidate before publishing state, notifications, or mount changes. Apply retention configured through the Recording API to its own track spans and history. Use the existing scheduler's clock boundaries for pruning and persist trimmed state. A failed operation leaves its previous state visible.

### Capacity and arbitration

Allow one track of each supported type per recording and at least two jobs per recording. A new recording initializes all three standard tracks. Deleting any track frees its slot, and a replacement gets a fresh token. Include capacity for every channel-managed entry plus a bounded pool of SOAP-only recordings in the advertised startup limit. Size the global job limit to allow at least two jobs per recording, including when all recording slots are occupied. Calculate per-recording spare values from the same reservation rules used to enforce creation. List local profiles that can supply compatible tracks, including for newly created recordings with no source binding. Keep aggregate rate limits consistent with the maximum supported recordable streams.

Determine the winner per destination track from configured Active jobs using descending priority and a stable tie break. Explicit mappings must reference tracks owned by the target recording and be compatible with the source. When mappings are omitted, assign tracks the source can supply. Keep mode separate from actual transfer state. A preempted track reports Idle, a winning track with a failing source reports Error, and an eligible recording window reports transfer only when media is available. Replace a winner's open span at the handoff UTC boundary and retain prior footage. Reevaluate eligibility and job state when a job, track, source, receiver, or recording window changes.

### Protocol and Receiver integration

Reuse namespace-aware request validation and the shared HTTP/SOAP writers. Match operation payloads and actions to the WSDL, register operation-specific access classes, and map typed recording errors to the specification's SOAP fault code and subcodes. Resolve a Recording/Receiver service's unknown SOAP action to a SOAP fault while limiting the dispatcher change to the affected routes.

Register Receiver through the existing service factory and Device discovery paths. Support Receiver capabilities, listing, lookup, create, configure, mode, state, and delete according to the Receiver contract. Advertise the limits and transport modes the implementation supports. Use GStreamer's RTSP client on a managed worker to honor AlwaysConnect, AutoConnect and NeverConnect over unicast UDP, direct interleaved RTSP/TCP, and RTSP tunneled over HTTP/TCP. Map the ONVIF transport selectors to those three distinct connections. Derive job availability from the configured stream and its received media, with bounded reconnect and clean teardown. For supported compressed video inputs the synthetic recording pipeline models decoded video as JPEG. Preserve the existing supported audio and metadata formats and expose the archived synthetic format consistently. Validate URI and transport configuration with the existing authorization path, avoid logging credentials, and keep connection work outside the archive mutex. Job auto-creation and reference-counted Receiver cleanup share the job transaction. Reject deletion of a manually managed Receiver while jobs still reference it according to the Receiver fault contract.

Register `tns1:Receiver/ChangeState` and `tns1:Receiver/ConnectionFailed` with the Event service and publish their Receiver 26.06 §5.6 messages from the connection lifecycle. Ignore notifications from superseded configuration revisions. Keep credentials out of event URIs and diagnostics, and validate both topic discovery and PullPoint delivery against a controlled source.

### Search, Replay and Event integration

Expose immutable per-track archive views to Search and Replay, maintaining the existing Search token snapshot semantics. Track availability events follow actual retained intervals. Adapt replay media selection, SDP, and archive clock handling to use the available per-track descriptors and tokens, including recordings without video. Remove stale mount availability for deleted recordings and make subsequent setup and playback revalidate current track identities and coverage. Keep the WebUI on its channel-managed association and report the current job state and actual archive coverage there.

Publish Recording Control lifecycle, configuration, job state and applicable data deletion events through the shared Event source after successful commits. Use the existing event topic registration and property synchronization mechanisms and the normative Source/Data field definitions. Distinguish job mode history used by archive search from live effective job-state changes.

## Risks and trade-offs

- Priority transitions and reconnect callbacks can race with configuration updates. Serialize the archive changes and discard connection results whose configuration revision is obsolete.
- Per-track timelines can expose gaps or different source descriptors within one recording. Validate Search media attributes and replay selection against the same timestamped spans.
- A full archive or failed save must leave no orphaned track, job, Receiver, mount, or notification. Test candidate rollback, retries, and concurrent creation at the limit.

## Migration plan

Load existing unversioned archives and publish the upgraded format using the existing atomic replacement mechanism on the first successful save. Preserve existing startup behavior and the empty-archive marker after deleting the last recording. Document that reverting the binary after an upgraded save requires restoring a pre-upgrade copy of the archive.

## Protocol references

- [ONVIF Recording Control 26.06, §§5.2–5.20, 5.25 and 5.29](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf)
- [Recording WSDL from the 26.06 release](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/recording.wsdl)
- [ONVIF types XSD from the 26.06 release](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd)
- [ONVIF Receiver 26.06](https://www.onvif.org/specs/2606/ONVIF-Receiver-Service-Spec-v2606.pdf) and [Receiver WSDL](https://www.onvif.org/yaml/wsdl-viewer.php?file=/ver10/receiver.wsdl)
- [ONVIF Streaming 26.06, §§5.1.1.1, 5.1.1.3 and 5.1.1.5](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf)
- [ONVIF Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf) and [Device and Event WSDLs and schemas](https://www.onvif.org/profiles-specifications-new/)
- [ONVIF Recording Search and Replay interfaces](https://www.onvif.org/profiles/specifications/specification-history/june-2026/)
