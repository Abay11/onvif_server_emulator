# Tasks

## 1. Initialize the recording archive

- [x] 1.1 Add the shipped configuration setting and one-time archive initialization. Start a continuous main-stream job on each configured channel with 24 hours of coverage at a shared UTC boundary. Resume existing archives and support an empty startup when initialization is disabled.
- [x] 1.2 Document the default archive setup, opt-out, and SOAP procedure for querying a prepared archive in `docs/NVR_CHANNELS.md`.

## 2. Advertise Search capabilities

- [x] 2.1 Share Search capability serialization between Device and Search. Include the capabilities in `GetServices` when `IncludeCapability` is true and return the Search address for the request transport.

## 3. Handle recording results and Search sessions

- [x] 3.1 Apply track filters and the union of recording and source selectors to the shared archive. Return the specified faults for invalid selectors and preserve the identities of cleared recordings.
- [x] 3.2 Use shared result parameter and cursor handling for recording and event searches. Honor `MaxMatches` and `MaxResults`, return available results promptly when search work is exhausted, and serve stable pages without duplicates across concurrent fetches.
- [x] 3.3 Report `Completed` on the final page and retire the session. Renew unfinished sessions on successful requests, support `KeepAliveTime` up to at least ten seconds, and return `InvalidToken` for unknown, expired, wrong-kind, ended or completed sessions. Document when clients should stop polling.
- [x] 3.4 Publish completed synthetic recording coverage through the shared archive. Add regression coverage for different `MinResults` values and direct lookup of an active recording at the same coverage boundary, advancing bounds in new queries, stable results on an existing token, and exact bounds after stopping.
- [x] 3.5 Verify and, where needed, correct Metadata track capture for new recordings from configured sources, including first startup. Cover both Metadata predicates against recordings with and without recorded Metadata, and compare the saved track identities exposed by Search and Recording Control.

## 4. Describe archive event topics

- [x] 4.1 Publish the RecordingHistory topic descriptions in `GetEventProperties` with the namespaces, recording and track token fields, and state fields used in Search notifications.
- [x] 4.2 Cover the SOAP flow from `GetRecordings` through `GetRecordingInformation` to scoped `FindEvents`. Verify forward and backward ordering, endpoints inside, on and outside the recording bounds, virtual states and `MaxMatches=1`. Retain coverage for the empty recording token fault.
- [x] 4.3 Cover event session renewal and expiry with pending matches and a partial page. Verify a successful fetch extends the lifetime, a fetch succeeds past the original deadline, and the token returns `InvalidToken` after the renewed deadline.
