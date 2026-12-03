# Design

## Context

`onvif/RecordingArchive.*` persists per-channel entries with stable recording and job tokens, saved stream descriptors, an Active flag, and UTC intervals. `Server.cpp` resumes jobs during startup. The admin API currently exposes channel, profile, and job state. `recording_search_service.cpp` exposes archive lookup and recording search sessions, with no active event search handlers. The 24-hour fallback in `onvif/Recording.cpp` belongs to the legacy model. The live services use `RecordingArchive`.

The RTSP `pre-play-request` hook in `rtsp/ArchiveReplay.cpp` already chooses the first overlap with stored intervals and rewrites it to an NPT range. The change makes that selection use the same normalized coverage and time snapshot as Search.

## Goals / Non-Goals

**Goals**

- Keep one durable archive, preserve channel bindings, and make historical edits atomic across the selected channels.
- Decouple job mode from track availability during randomized gaps. Make archive state observable consistently across HTTP, SOAP, and RTSP.

**Non-Goals**

- The simulation boundary is recording-history events and synthetic archive media. Detector history and metadata-track ingestion belong to separate capabilities.

## Decisions

### Archive representation and editing

Keep `recording_archive.json` in the configuration directory. Extend the existing format additively with a template per recording and the recording/job state history needed for ONVIF recording-level events. Missing template fields default to continuous. Preserve saved source, profile, job, recording, and track identities. Use the existing atomic write and mutex-protected candidate publication path for every mutation. Take a consistent snapshot with one sampled archive time per read.

Treat coverage as half-open UTC intervals `[start, end)`. Subtract the fill window from old coverage, splitting intervals at its boundaries where needed, append generated intervals, and expose sorted coverage with adjacent spans coalesced. Keep any open interval and cadence boundary explicit internally. Availability consumers use the same coverage logic for open intervals, zero-length recovery fragments, and empty archives. An empty archive remains a valid recording entry. Return schema-valid empty or optional fields when there are no span bounds.

The admin API keeps the existing route and distinguishes start, stop, fill, and clear actions. A fill submits explicit channel tokens with stream choices for unconfigured channels, absolute UTC endpoints, and template settings. The UI expands an explicit Select all into the displayed eligible set so catalog changes cannot silently widen a request. Validate every target and preserve bound stream selection before saving. Existing bindings remain usable for historical edits even if the historical source has since been removed. Use the administrator session and existing same-origin mutation guard. Display saved coverage with gaps, job mode, and template. Use timezone-labeled date/time inputs and convert to UTC before submission. Confirm full-channel clearing and identify the channel to be cleared.

### Template generation and Active scheduling

Use a seedable random generator in tests. For historical randomized fill, begin at the left boundary. Sample a recording duration uniformly between the minimum and the smaller of the maximum and time remaining. After each recording, sample the gap within its configured bounds. Stop when the drawn gap and another minimum-length recording do not fit. The trailing uncovered remainder is outside the bounds for gaps between generated recordings. Enforce checked arithmetic and a generation size budget before committing a batch.

Use one cancellable scheduler for Active jobs, owned by the server and synchronized with archive mutations. An Active continuous job starts an open interval. An Active randomized job starts a recorded phase, then durably records transitions between recording and gap phases. Keep timer durations on a monotonic clock and archive timestamps in UTC. Serialize timer callbacks with start, stop, fill, clear, suspend and resume, and recheck the selected job and phase before applying a scheduled transition. Cap each randomized open interval at its planned phase end. Use scheduled boundaries to avoid drift and reconcile delayed callbacks before serving a coverage snapshot. Expose a new recorded phase only after its archive mutation is durable. Failed writes leave the previous durable state in place and use a bounded retry with observable errors.

The same job transition path handles WebUI and SOAP. Activation and successful startup of a previously Active job begin a new phase with its saved template. Idle closes any open recording at the transition and cancels pending phases. On fill, close the current phase at application time as needed to preserve elapsed footage, apply the historical edit, then start a new phase with the new template when the job is Active. Clear all footage and archived recording events for the target, then open a fresh phase at clear time if Active. A graceful shutdown checkpoints the open phase and stops the scheduler before dependent objects are destroyed. On unclean exit the server recovers at least the last durable boundary, using the existing conservative handling of an uncheckpointed open span and leaving downtime uncovered.

### Recording Search events

Extend the existing Search service with typed recording and event sessions, sharing bounded session expiry and state handling. Capture scope and a stable archive snapshot when `FindEvents` starts. Resolve the normative union of included source and recording selectors, then apply the recording information filter and notification topic and message filters per the ONVIF dialects. Reuse compatible filter and SOAP helpers and report the prescribed unsupported-filter or resource fault where applicable. Keep `GeneralStartEvents` consistent with support for virtual recording state only.

Derive `RecordingHistory/Track/State` transitions from contiguous coverage on each actual track, so filling, replacing, and clearing require no separate persisted track event index. Use persisted recording start and stop transitions for `RecordingHistory/Recording/State`, as job mode can span several track intervals. A historical fill does not imply a client-issued start or stop. Existing archives can derive track events from saved coverage, with recording-level transitions becoming durable as they occur. An Active clear can seed the state for the new archive at the clear boundary. Virtual property results use the state at the requested boundary, are marked as start state, and retain true forward-time values in either search direction. A still-open track has no false transition at the snapshot time.

Implement READ_MEDIA on both event operations. Use the WSDL action and message types, including qualified notification payloads and XML field order. Order results by search direction with deterministic ordering for ties, enforce `MaxMatches`, and page without duplicates. Communicate completion with the final page. Handle `MinResults` and `WaitTime` under the operation's completion rules and follow ONVIF behavior for `GetSearchState`, `EndSearch`, expired tokens, and cross-kind result calls. Completed snapshots answer without waiting for future recording.

### Replay range handling

Keep URI, SDP, track identity, and JPEG packetization on the existing path. On each replay PLAY, use the shared coverage snapshot to locate the requested time or next eligible forward fragment. Preserve the requested end, so a fragment beginning exactly at that end is outside the range. If no eligible footage exists, return `457 Invalid Range`. Otherwise map the selected fragment to GStreamer and set the Replay timestamp offset to its actual UTC start point. Keep the existing documented forward, single-fragment simulation boundary for a PLAY that later reaches a gap. An already accepted PLAY uses its selected portion. Subsequent requests select from the current committed archive.

### Protocol references

Use the June 2026 ONVIF release pinned in the repository. Recording Search 26.06 §§5.2, 5.9–5.10, and 5.18–5.22 cover search scope, results, session lifecycle, and recording event definitions. Use its `search.wsdl` and imported `onvif.xsd`, `common.xsd`, WS-Addressing, and WS-Notification definitions. Use the pinned Recording Control 26.06 and Replay Control 21.12 contracts for existing job and replay URI operations. [Repository protocol references](../../../../docs/NVR_PROTOCOL.md) · [Recording Search 26.06](https://www.onvif.org/specs/srv/rsrch/ONVIF-RecordingSearch-Service-Spec.pdf) · [Pinned Search WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/search.wsdl)

Use Streaming 26.06 §§6.3 and 6.5.4 for Replay timestamp and start selection and RTSP 1.0 §11.3.8 for a range without usable footage. Document the existing single-fragment Replay simulation boundary under the recording documentation. [Streaming 26.06](https://www.onvif.org/specs/stream/ONVIF-Streaming-Spec.pdf) · [RFC 2326](https://www.rfc-editor.org/rfc/rfc2326.html)

## Risks / Trade-offs

- Large windows with short durations can generate many intervals and event results. Bound generation and event session resources, present a clear error for an oversized fill, and preserve the previous archive.
- An open phase can race with a fill, clear, mode switch, or shutdown. Commit through one archive mutation path and invalidate stale phase work after a mode or template change.
- RTSP range handling goes through both the archive and GStreamer. Exercise the wire response, first RTP timestamp, and empty-range error under TCP, plus the documented network smoke.
- Clear can leave an empty persistent entry, which older builds cannot load. Back up the existing archive before downgrading an installation that uses the new format.

## Migration Plan

Load existing archives in place with a continuous default and unchanged identifiers. Write the extended fields on the next successful mutation. Validate upgrades with a copy of an existing archive that includes closed and open intervals. For rollback, restore a pre-upgrade configuration copy and its archive together.
