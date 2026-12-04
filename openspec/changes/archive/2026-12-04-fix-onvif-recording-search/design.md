# Design

## Context

Search currently closes each open archive interval at the snapshot's wall-clock time. This makes `LatestRecording` and per-track `DataTo` change even between adjacent lookups of the same active recording. A Video+Audio archive has no match for predicates requiring Metadata. A positive event search needs a valid recording token and archived track or recording state. An empty token currently produces the required `InvalidToken` fault during recording lookup.

Use the ONVIF 26.06 [release documents](https://www.onvif.org/profiles/specifications/specification-history/june-2026/), [Recording Search specification](https://www.onvif.org/specs/srv/rsrch/ONVIF-RecordingSearch-Service-Spec.pdf) §§ 5.2–5.10 and 5.19–5.22, and [Core specification](https://www.onvif.org/onvif/specs/core/ONVIF-Core-Specification.pdf) § 8.1.2.2. The [pinned WSDL/XSD tree](https://github.com/onvif/specs/tree/26.06/wsdl) contains `ver10/search.wsdl` and `ver10/schema/onvif.xsd`, the Device, Recording Control and Event WSDLs, and the imported definitions. Use WSDL spellings for XML where PDF labels vary, such as `KeepAliveTime` and the response field `Endpoint`. The emulator advertises Search version 20.12.

## Goals / Non-Goals

**Goals**

- Keep capabilities, archive information and session behavior consistent across the normal SOAP entry points.
- Make the test preconditions reproducible for both empty archives and a multi-channel archive with known tracks and UTC intervals.

**Non-Goals**

- New generic metadata, image, natural-language or PTZ search modes, detector-history persistence, and expanded live notification delivery.

## Decisions

1. Share a Search capabilities payload builder between the Search response and the Device listing. This keeps both endpoints tied to the same implemented features and avoids reliance on per-service JSON values for these flags. Use the existing transport-aware address generation and emit the capability wrapper in WSDL order before Version.
2. Keep the existing archive snapshot at session creation. Use the same recording information for selection and serialization and reuse the existing filter parser. Publish simulated open intervals through the last completed recording boundary, on a fixed cadence anchored to the open interval. Keep exact ends for closed intervals and committed edits. Use the same published coverage in Search summary, direct information, result snapshots, media attributes and Replay. This models the newest available data for synthetic recording and lets the active timeline advance independently of SOAP request timing. Capture one archive view per operation so a boundary cannot split the recording and track bounds within one response.
3. Drive readiness and lifetime from the session kind, remaining matches, and expiry. The result set is gathered eagerly, so a response can return as soon as the requested page is available or search work is exhausted. Honor page bounds and parse the optional parameters under the same rules for both result operations. Keep a token valid across intermediate pages, then retire it on the response that drains the search. Use the guarded cursor/expiry transition to prevent concurrent fetches serving the same page. Preserve the existing deprecated `GetSearchState` compatibility route and keep its active-session state consistent with the results path.
4. Derive track descriptors from the configured recording source when the archive creates a recording, including initial archive setup. A Metadata-enabled source must retain that track in the saved snapshot and expose its available synthetic coverage through the same token used by Recording Control and Replay. Retain the saved source descriptors on restart. Cover positive and negative Metadata filtering with Video, Video+Metadata and Video+Audio+Metadata recordings, and keep the capability flags tied to the implemented operations.
5. Use `GetRecordings` to obtain the recording token and `GetRecordingInformation` to obtain the bounds for an event search. Derive the scoped event ranges from a stopped recording with known fragment boundaries and use filters for the recording history topics declared by `GetEventProperties`. Exercise boundary inclusion, direction and `MaxMatches` separately from session renewal and expiry. Renewal requires an intermediate page with more matches pending.

6. Add a configuration setting for initial archive setup and enable it in the shipped configuration. After loading the channel catalog and before serving requests, use the existing archive source snapshots and persistence to create the main-stream recordings as one saved operation. Capture one UTC timestamp `T` for all channels, seed `[T - 24h, T)` and start the open continuous intervals at `T` so Search and Replay see contiguous coverage. Use the presence of a saved archive as the guard, including a file with empty coverage, and use the normal resume path for saved archives. Configurations without the new setting retain explicit recording setup.

## Risks / Trade-offs

- A client that polls after the final recording page now receives `InvalidToken`. Stop polling when the final page reports `Completed`. Exercise keep-alive on multi-page sessions with outstanding matches. Measure renewal beyond the original deadline and expiration after the refreshed deadline.
- An active interval becomes visible in increments. Keep the publication cadence short, preserve the startup join and exact closed bounds, and verify that advancing coverage remains consistent with Replay.

## Migration Plan

Deploy the handler changes using the standard build. The shipped defaults initialize the first 24 hours for a fresh archive. Existing archive storage can be reused across deployment and rollback. Search tokens belong to the running server process, so clients start a new search after restart.
