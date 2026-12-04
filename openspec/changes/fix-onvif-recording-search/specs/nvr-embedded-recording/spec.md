# Spec Delta

## ADDED Requirements

### Requirement: Initialize a continuous archive on first startup

With the shipped defaults and no saved archive, the emulator SHALL initialize an Active continuous recording on the main stream of every configured channel. Each recording SHALL cover the 24 hours ending at a common UTC startup time and continue from that boundary. Subsequent startups SHALL load the saved archive and use the normal job resume rules.

#### Scenario: Start with the shipped defaults and a fresh archive

- **WHEN** the server starts with the shipped configuration and no `recording_archive.json`
- **THEN** Recording Control reports one Active job on the main stream of each channel
- **AND** Search reports coverage starting exactly 24 hours before the shared UTC startup time and extending as recording continues, with Replay available across the startup boundary

#### Scenario: Restart after an operator stops a job or clears footage

- **WHEN** the server restarts with a saved archive and the same available recording streams after an operator stopped a job or cleared footage
- **THEN** it retains the saved recording and job identities, restores the saved job mode, and preserves the effect of the clear
- **AND** startup adds no historical fill to the saved archive

#### Scenario: Start with initial archive setup disabled

- **WHEN** the configuration disables initial archive setup and no saved archive exists
- **THEN** recording starts with an empty archive ready for explicit recording control

### Requirement: Discover Recording Search capabilities

Device `GetServices` SHALL advertise the enabled Recording Search service at its configured client-facing address and expose the same Search capability values as Search `GetServiceCapabilities` when `IncludeCapability` is set.

#### Scenario: Discover Search with capabilities requested

- **WHEN** a client sends `IncludeCapability=true` or `1`
- **THEN** the Search service entry has a `tds:Capabilities` wrapper containing `tse:Capabilities` with the same namespace and capability values as the direct Search response
- **AND** `MetadataSearch` and `GeneralStartEvents` are false for the current simulation

#### Scenario: Discover Search without capabilities

- **WHEN** a client sends `IncludeCapability=false` or `0`
- **THEN** the Search entry still provides its namespace, address and version and omits the capabilities wrapper

### Requirement: Query recording information from the shared archive

Recording Search SHALL derive its summary, recording information and recording search results from the Recording Control archive. Each query SHALL report recording identities and saved source and track data consistently, with UTC bounds reflecting the footage available in its archive snapshot.

#### Scenario: Search a populated archive

- **WHEN** the archive contains stopped recordings and the client runs an unrestricted search
- **THEN** search returns the same set of recording tokens as `GetRecordings`
- **AND** each result agrees with `GetRecordingInformation` for the same stable archive, including track tokens, types, status and UTC bounds
- **AND** `GetRecordingSummary` reports the number of recordings and the oldest and newest actual footage timestamps

#### Scenario: Compare searches and direct lookup for an active recording

- **WHEN** a client searches for an active recording with different `MinResults` values and queries the same token using `GetRecordingInformation` while the published archive coverage is unchanged
- **THEN** the searches return the same matching recordings, subject to their page and search limits, and report the same `LatestRecording` and per-track `DataTo` as the direct lookup
- **AND** each search retains its captured coverage across pages while new searches and direct lookups reflect newly available footage

#### Scenario: Publish new coverage for an active recording

- **WHEN** an active recording has an open simulated interval
- **THEN** its exposed UTC end advances at completed synthetic recording boundaries and is shared by the recording information, summary, track coverage and Replay
- **AND** stopping or editing the recording exposes the committed coverage to subsequent queries

#### Scenario: Query an empty archive or a cleared recording

- **WHEN** the archive has no recording identities
- **THEN** the summary count is zero, the required dates use the Unix epoch, and an unrestricted search yields an empty `Completed` page
- **WHEN** a cleared recording retains its identity but has no footage
- **THEN** the recording remains queryable and omits its footage bounds and track information

#### Scenario: Request recording information with an invalid token

- **WHEN** the supplied recording token is empty or unknown
- **THEN** `GetRecordingInformation` returns the SOAP Sender fault with `ter:InvalidArgVal` and `ter:InvalidToken`

### Requirement: Filter archive recording searches

`FindRecordings` SHALL search all recording identities for an empty scope, or the union selected by the recording and source lists for a restricted scope. It SHALL apply `RecordingInformationFilter` to each candidate's recording information using the ONVIF search XPath dialect and apply `MaxMatches` to the matching set.

#### Scenario: Filter by recorded track types

- **WHEN** stopped recordings with Video, Video+Metadata and Video+Audio+Metadata tracks are searched using the Video, Audio, Metadata, Video+Audio and Video+Metadata track predicates
- **THEN** Video matches all three, Audio and Video+Audio each match the third, and Metadata and Video+Metadata each match the second and third
- **AND** a valid expression without matches returns an empty completed result

#### Scenario: Search a new recording from a metadata-enabled profile

- **WHEN** an archive records footage from a profile with an enabled Metadata track, including during initial archive setup
- **THEN** the saved recording exposes Metadata in `GetRecordingInformation` and matches the Metadata predicate in `FindRecordings`
- **AND** a recording with both covered Video and Metadata tracks matches the combined predicate
- **AND** recordings without Metadata coverage are excluded from both Metadata queries

#### Scenario: Combine source and recording selectors

- **WHEN** a source selector and an explicit recording token overlap and a recording information filter is present
- **THEN** the response includes each matching recording once and excludes candidates outside the union or failing the filter

#### Scenario: Reject invalid recording search inputs

- **WHEN** a recording selector names an unknown recording or a supported source selector names an unknown source
- **THEN** the service returns the applicable `InvalidToken` or `InvalidSource` SOAP fault

### Requirement: Page and terminate Search sessions

Recording and event searches SHALL provide isolated tokens and stable, nonrepeating pages. `MaxMatches` SHALL cap the whole search and `MaxResults` SHALL cap a page. An unfinished search SHALL follow ONVIF readiness and wait rules for `MinResults` and `WaitTime`. The final page SHALL report `Completed` and terminate its token.

#### Scenario: Read a limited recording search in pages

- **WHEN** three recordings match and a client requests `MaxMatches=2` and pages with `MaxResults=1`
- **THEN** the first page contains one recording and reports `Searching`
- **AND** the second page contains a different recording and reports `Completed`
- **AND** a further fetch returns `InvalidToken`

#### Scenario: Fetch results below the requested minimum

- **WHEN** search work is finished and the remaining matches are fewer than `MinResults`
- **THEN** the fetch returns promptly with the remaining results subject to `MaxResults`
- **AND** valid `MinResults` and `WaitTime` values beyond the supported range are adapted without a fault

#### Scenario: Refresh, expire or end a token

- **WHEN** a client uses an unfinished session before its `KeepAliveTime` expires
- **THEN** a successful session request refreshes its lifetime, with support through at least ten seconds
- **WHEN** a session expires, is explicitly ended, or is addressed by an operation for a different search kind
- **THEN** the result request returns `InvalidToken`

## MODIFIED Requirements

### Requirement: Search archive recording events

The Recording Search service SHALL implement `FindEvents` and `GetEventSearchResults` over the saved archive, with the ONVIF search scope, filters, ordering, start states, and token lifecycle. Track availability events SHALL represent actual archived starts and ends, and their track and recording tokens SHALL match Recording Control and Replay.

#### Scenario: Search across a filled archive and a gap

- **WHEN** a client searches for track state across two archived fragments separated by a gap
- **THEN** result timestamps and `IsDataPresent` values describe the actual availability transitions of the requested tracks
- **AND** `GetMediaAttributes` returns those tracks inside recorded footage and returns no attributes for them in the gap

#### Scenario: Request virtual start state in a gap

- **WHEN** a client requests `IncludeStartState` for a track search starting strictly inside a gap
- **THEN** the virtual start state reports no data present
- **AND** a query wholly inside that gap with `IncludeStartState=false` has no track availability transitions

#### Scenario: Search backwards and page through results

- **WHEN** a client supplies an earlier endpoint and pages with `MaxResults`
- **THEN** the search returns matching events in descending time order, without repeating results across pages, and preserves their forward-time property values
- **AND** virtual state is included at both boundaries when requested by `IncludeStartState`

#### Scenario: Edit the archive during a search

- **WHEN** an administrator edits a channel after a client starts an event search
- **THEN** the existing token continues to page through its original search results and a new search sees the committed footage

#### Scenario: Submit an unsupported filter or invalid session token

- **WHEN** a client supplies an unsupported search filter or tries to page through an expired, ended, unknown, or wrong-kind search token
- **THEN** the service returns the applicable ONVIF SOAP fault

#### Scenario: Search around saved recording boundaries

- **WHEN** a client obtains a recording token from `GetRecordings`, reads its bounds through `GetRecordingInformation`, and uses the token to scope forward and backward searches with endpoints inside, equal to, and outside those bounds
- **THEN** returned track transitions fall within the requested range and use the forward-time property values in either direction
- **AND** when virtual state is requested, it is included at `StartPoint` for a forward search and at both endpoints for a backward search
- **AND** actual transitions at an included boundary remain searchable
- **AND** the recording and track state topics and fields agree with their descriptions in the Event service topic set

#### Scenario: Limit an event search to one match

- **WHEN** multiple recording events match and the client submits `MaxMatches=1`
- **THEN** the result contains only the first matching event in the requested direction

#### Scenario: Renew an unfinished event search or let it expire

- **WHEN** a scoped event search has more results than fit in the requested page and the client fetches a page before `KeepAliveTime` elapses
- **THEN** the event search remains usable beyond its original deadline until the renewed deadline, provided results are still pending
- **AND** fetching from an unfinished event search after its current deadline returns `InvalidToken`
