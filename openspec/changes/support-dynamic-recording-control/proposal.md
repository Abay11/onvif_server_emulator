# Proposal

## Why

Recording Control exposes the seeded archive and permits changing job mode, but clients cannot create or remove recordings, tracks, or jobs. The supplied regression report shows two passing capability checks and four failures covering dynamic recording creation, track configuration, and job priority with Media Profile and Receiver sources.

## What Changes

- Implement dynamic recording and track creation, configuration and deletion, with persistent tokens and independent track histories.
- Implement job creation, configuration, deletion and per-track priority arbitration for local Media Profiles and configured Receivers. Support automatic Receiver creation and cleanup for the job workflow.
- Support incoming RTP over UDP, RTSP over HTTP/TCP, and direct interleaved RTSP/TCP. Publish the Receiver state-change and connection-failure events.
- Advertise working capabilities consistently across Recording and Device. Report spare job and track capacity that clients can use.
- Return SOAP 1.2 responses and faults for Recording operations, including the previously unregistered deletion requests.
- Make archive changes visible to Search, Replay, Recording Storage, and Recording Control event subscribers.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains dynamic Recording Control, Receiver-backed jobs, priority arbitration, and capacity reporting.

## Impact

Recording Control and Device SOAP handlers, the Receiver service and its RTSP source lifecycle, the shared archive and scheduler, Recording Search, Replay, the Recording Storage WebUI, and the shared Event service are affected. Existing saved archives and channel controls need migration and regression coverage.
