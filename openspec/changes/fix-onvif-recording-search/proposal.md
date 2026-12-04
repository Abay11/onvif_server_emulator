# Proposal

## Why

Recording Search needs consistent discovery, archive data and pagination. On an active recording, successive searches and direct lookups currently report different end times because each snapshot extends coverage to its own request time.

## What Changes

- Enable continuous recording on the main stream of every configured channel by default. On the first startup, initialize the archive with uninterrupted coverage for the preceding 24 hours and continue recording from the same boundary.
- Advertise the same Search capabilities through Device `GetServices` and Search `GetServiceCapabilities`.
- Apply recording scope and track filters consistently with recording identities and UTC bounds exposed by the shared archive.
- Publish active coverage at completed synthetic recording boundaries so that searches and direct lookups agree while the recorded data is unchanged.
- Preserve configured Metadata tracks in archive snapshots and return them in track-filtered queries when they have recorded coverage.
- Correct recording pagination, result parameter handling, and session termination. Keep event searches tied to archive recording tokens.
- **BREAKING** for clients that poll a recording search token after receiving its final `Completed` page. The token will expire at completion as required by the Search session contract.
- Document how to populate a disposable archive through the existing recording controls and look up its recordings through SOAP.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains requirements for initial archive coverage, Search discovery, recording queries and result sessions and extends event-search coverage.

## Impact

Affects the shipped configuration, shared recording archive, Replay, the Device, Recording Search and Event SOAP handlers, and the NVR guide.
