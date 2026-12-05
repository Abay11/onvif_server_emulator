# Proposal

## Why

The shipped main profile has no Metadata association, and the reported archive exposes only Video and Audio. Both recording filters that require a Metadata track therefore return an empty completed result. The event-search cases stopped at a recording lookup with an empty token, so the report provides no result from `FindEvents`.

## What Changes

- Associate the shipped main stream with its existing event metadata configuration so a fresh default archive has Video, Audio, and Metadata tracks available to Search and Replay.
- Document how to prepare a Metadata-enabled recording alongside existing archive data and how to select a valid recording and interval for an archive event search.
- Verify both Metadata track predicates and the existing archive event contract using recorded footage and valid tokens. Fix a Search handler only if its response differs from the ONVIF contract for those requests.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` requires Metadata in the shipped main-stream recording on first startup and preserves saved track descriptors when a profile association changes.

## Impact

The shipped main profile will advertise a live metadata track in addition to supplying it to new synthetic recordings. The change affects `server_configs/channels.config`, Recording Search, Recording Control, Replay, and the NVR guide.
