# Design

## Context

The archive stores a source snapshot when a channel first acquires a recording. The same source snapshot drives track reporting in Recording Control and Search and track selection in Replay. The archive has one recording per channel. If a profile association changes later, resuming, filling or clearing that channel continues to use its saved track descriptors.

Use [ONVIF Recording Search 26.06](https://www.onvif.org/specs/srv/rsrch/ONVIF-RecordingSearch-Service-Spec.pdf) §§ 5.2–5.10 and 5.19–5.22 and the [26.06 WSDL and schema tree](https://github.com/onvif/specs/tree/26.06/wsdl). Use `ver10/search.wsdl`, `ver10/recording.wsdl`, `ver10/events/wsdl/event.wsdl`, and `ver10/schema/onvif.xsd` with their imports for the SOAP contract.

## Goals / Non-Goals

**Goals**

- Use the existing source snapshot path for the shipped profile and normal first-start initialization.
- Make archive track coverage and event behavior observable through the public Recording Control, Search and Replay operations.

**Non-Goals**

- Generic metadata content search and persistence of live detector history.

## Decisions

1. Set the shipped main profile `ProfileToken0` to use `MetadataToken0` in `server_configs/channels.config`. The shipped metadata transport already defaults to enabled. First startup resolves the association and saves it with the existing Video and Audio descriptors when initializing the 24-hour archive. Replay uses that snapshot to provide synthetic empty metadata frames for the recorded interval.
2. Keep saved descriptors authoritative after an upgrade. Adding Metadata to a live profile must preserve the identity and historical coverage of a recording already bound to that profile. Use a configured channel without a saved recording to add Metadata to an existing installation. For a single-channel installation with an existing recording, use a separate configuration directory for a fresh archive.
3. Apply the `Metadata` and `Video + Metadata` predicates to actual tracks with coverage. For stable footage, compare the tokens and track types reported by Recording Control and both Search lookup paths, and compare the UTC bounds in the Search responses. A valid predicate with no matching recordings yields an empty `Completed` page.
4. Use `GetRecordings` to discover a recording token, then `GetRecordingInformation` to find the UTC bounds of a stopped recording. Choose a known contiguous interval within those bounds, since the archive can contain gaps. Scope `FindEvents` with the returned token and use the topics published by `GetEventProperties`. Track state follows the archived coverage transitions and recording state follows saved start and stop transitions. The empty-token response follows the standard `InvalidToken` fault. Review the event handlers only if valid requests expose a contract discrepancy.

## Risks / Trade-offs

- The shipped main live profile will expose an additional metadata track. Verify the default Media and Media2 profile association, the live SDP and continued Audio and Video delivery.
- A saved Video and Audio archive will still be excluded from positive Metadata predicates. Document both routes to a new Metadata-enabled recording and verify that startup with the prior archive preserves its descriptors and historical coverage.
- Lifetime checks require matches to remain after a fetch. Limit the result page to one item and select enough archive transitions to keep the session unfinished through the expiry check.

## Migration Plan

Deploy the updated shipped profile with metadata transport enabled. Keep the existing archive when upgrading. To restore a Video and Audio live main profile, remove its Metadata association. Existing recordings continue to use their saved source snapshots.
