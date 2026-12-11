# nvr-embedded-recording Specification

## Purpose

Let administrators simulate an embedded NVR archive for selected channels and let ONVIF clients observe it consistently.

## Requirements

### Requirement: Selective recording control

The admin WebUI SHALL allow administrators to select channels and their recording streams, display job state, and start or stop simulation without restart. On first start, the device SHALL create a Recording and RecordingJob for the selected channel if they do not already exist. Repeated starts and stops SHALL be idempotent.

#### Scenario: Enable recording on selected channels

- **WHEN** an administrator starts recording on two of three unconfigured channels
- **THEN** there is one active recording job and one recording for each selected channel and no job or recording is created for the third

#### Scenario: Stop and resume recording

- **WHEN** an administrator stops an active job and later restarts it
- **THEN** the job is Idle during the gap, preserves its job and recording tokens on restart, and opens a new simulated time interval

### Requirement: Consistent ONVIF archive

Recording Control, Recording Search and Replay Control SHALL refer to the same recordings, jobs, sources, tracks and UTC intervals. A stopped recording SHALL retain its searchable archive. SOAP changes to channel-managed jobs and their archive SHALL be reflected in the WebUI.

#### Scenario: Search and replay a stopped channel

- **WHEN** a client searches for a source with a stopped recording and requests replay for the returned token
- **THEN** search reports the matching source and archive bounds, and replay resolves to the recording's synthetic media

#### Scenario: Filter the recordings by source

- **WHEN** a client searches for one recorded channel after recording two channels
- **THEN** the results contain recordings for the requested source

#### Scenario: Request an unknown recording

- **WHEN** a client submits an unknown recording token to GetReplayUri
- **THEN** the device returns the applicable recording fault

### Requirement: Simulated recording intervals

The emulator SHALL retain simulated UTC intervals, recording identities, job modes, and channel templates across a normal application restart in `recording_archive.json`. Replay SHALL simulate media only for available intervals. Active jobs SHALL generate footage according to the saved template from startup or activation. Recording jobs SHALL operate without writing video files.

#### Scenario: Replay across a recording gap

- **WHEN** a client requests replay across two recorded intervals separated by a period in which the job was Idle
- **THEN** the gap is not presented as recorded media

#### Scenario: Resume continuous simulation after restart

- **WHEN** a channel with the continuous template is Active when the server restarts and its source is available
- **THEN** saved history is restored and a continuous recording starts at server startup
- **AND** the server downtime remains a gap

#### Scenario: Continue randomized simulation

- **WHEN** a channel using the randomized template starts or resumes Active operation
- **THEN** it starts recording and alternates recorded fragments and gaps according to its saved bounds
- **AND** it reports Active during a generated gap, and switching to Idle freezes the archive at that time

#### Scenario: Apply a new template to an Active channel

- **WHEN** an administrator successfully fills a past window on an Active channel
- **THEN** the channel applies the new template to ongoing simulation from the time of the operation and preserves existing footage outside the window

#### Scenario: Load an archive saved before templates were supported

- **WHEN** the server loads an existing archive without a stored template
- **THEN** the archive keeps its saved identities and footage and uses the continuous template for new recordings

### Requirement: JPEG video in recording and replay

Replay SHALL serve baseline JPEG over RTP for recorded video tracks. Recording and Search operations that report a video encoding SHALL describe that track as JPEG. The JPEG stream SHALL retain the existing ONVIF replay timestamp format and use the archived time of the selected start point.

#### Scenario: Inspect and replay a recording

- **WHEN** a client reads the available video track information and requests replay for a recorded interval
- **THEN** the video track is reported as JPEG and the replay SDP and RTP payload agree with that encoding
- **AND** the playback timestamps refer to the requested UTC interval

#### Scenario: Replay an archive after configuration conversion

- **WHEN** the administrator upgrades an existing installation with simulated recorded intervals
- **THEN** Search and Replay use the previous recording, job, source, and track identities
- **AND** the same intervals and gaps are observable with JPEG video

### Requirement: Display archive time on replay video

The emulator SHALL burn a built-in date and time overlay into archive replay video. Each decoded frame SHALL show its ONVIF RTP extension `0xABAC` NTP instant converted to the emulator process's local time zone at whole-second precision. The overlay's presence and appearance SHALL be independent of the live OSD catalog and its Media2 and WebUI controls.

#### Scenario: Play from a covered clock time

- **GIVEN** the emulator runs in a non-UTC time zone and the requested start has video coverage
- **WHEN** a client starts replay with an absolute clock range
- **THEN** the first decoded frame displays the local date and time corresponding to the selected synchronization point for the request
- **AND** later frames display the local date and time of their own `0xABAC` timestamps in both supported rate-control modes

#### Scenario: Seek to a different archive point during playback

- **WHEN** a client performs a valid immediate seek on the current session, including to a gap with footage later in the range
- **THEN** the first decoded frame of the replacement PLAY displays the local date and time of the selected archive point carried in its `0xABAC` timestamp
- **AND** when the requested start falls in a gap, that frame displays the time of the next eligible fragment

#### Scenario: Reject a seek with no footage

- **WHEN** a client sends an immediate PLAY with no footage in the requested range
- **THEN** the existing replay frames continue to display dates and times matching their own `0xABAC` timestamps

#### Scenario: Replay independently of live OSD changes

- **WHEN** an administrator edits or deletes all of a channel's live OSDs through Media2 or WebUI
- **THEN** both new and open replay sessions continue to display their archive date and time with the built-in appearance

### Requirement: Historical fill for selected channels

Recording Storage SHALL let an administrator explicitly select one channel, a subset, or all channels and apply a UTC start, end, and template. A successful fill SHALL replace footage inside that period on the selected channels and preserve footage outside it. The entire selection SHALL be validated and saved atomically before success is reported.

#### Scenario: Replace part of an existing archive

- **WHEN** an administrator fills a period that intersects older and newer footage on two selected channels
- **THEN** the resulting footage inside the period follows the applied template
- **AND** footage outside the period, recording identities, and unselected channels are preserved

#### Scenario: Fill an empty channel or select all

- **WHEN** an administrator fills a channel without a recording, individually or through an explicit all-channels selection
- **THEN** the channel gets a recording and an Idle job bound to its selected valid stream and the archive is immediately searchable

#### Scenario: Reject an invalid fill

- **WHEN** the selection is empty, a source is invalid, the period is empty or ends in the future, or a required template parameter is invalid
- **THEN** the request fails with actionable feedback and all selected archives keep their previous state

#### Scenario: Fail to save a batch

- **WHEN** archive storage fails while applying a valid request to multiple channels
- **THEN** no selected channel publishes the proposed changes and the WebUI reports the save failure

### Requirement: Archived footage templates

The continuous template SHALL fill the entire selected period. The randomized template SHALL generate positive-duration recordings separated by positive gaps, drawing durations and internal gaps from the inclusive integer-second bounds supplied by the administrator. The generation SHALL stay within the chosen period and SHALL persist the exact generated intervals.

#### Scenario: Use fixed randomized bounds

- **WHEN** the recording minimum and maximum both equal 10 seconds, the gap minimum and maximum both equal 5 seconds, and the selected period is 42 seconds
- **THEN** the resulting recordings start at offsets 0, 15, and 30 seconds, each lasts 10 seconds, and the remaining two seconds have no recording

#### Scenario: Enforce minimum and maximum times

- **WHEN** the selected period can hold at least one recording and the minimum and maximum values differ
- **THEN** every generated recording and every gap between generated recordings satisfies its own bounds
- **AND** generation leaves the remaining tail empty when the selected gap and another minimum-length recording cannot fit

#### Scenario: Reject an impossible randomized template

- **WHEN** a bound is missing, nonpositive or inverted, or the selected period is shorter than the minimum recording duration
- **THEN** the archive is preserved and the administrator receives a validation error

### Requirement: Clear one channel's recorded footage

Recording Storage SHALL offer a confirmed clear action for an individual channel. Clearing SHALL remove all of that channel's saved footage and associated archived recording events while retaining its recording, job, track identities, selected template, and job mode.

#### Scenario: Clear an Idle channel

- **WHEN** an administrator confirms clearing an Idle channel
- **THEN** its archive has no footage in WebUI, Search, or Replay and remains empty after restart
- **AND** the recorded history of other channels remains available

#### Scenario: Clear an Active channel

- **WHEN** an administrator confirms clearing an Active channel
- **THEN** its old footage is no longer available to new searches and PLAY requests
- **AND** the job starts a new recording cycle at the clear time using its saved template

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

### Requirement: Replay start selection in a recording gap

Forward Replay SHALL start at the requested time's synchronization point when coverage exists. For an explicit clock start in a gap, it SHALL select the first synchronization point of the next recorded fragment when it lies within the requested range. A PLAY with no footage available within its range SHALL return RTSP `457 Invalid Range`.

#### Scenario: Start between two recordings

- **WHEN** a client issues forward PLAY starting in a gap and the next recorded fragment is within the requested range
- **THEN** the session starts at the next fragment and RTP timestamps identify the archived footage at that start

#### Scenario: The range ends before the next recording

- **WHEN** the requested range is wholly inside a gap or starts after all available footage
- **THEN** PLAY returns `457 Invalid Range` and sends no RTP for that request

### Requirement: Initialize a continuous archive on first startup

With the shipped defaults and no saved archive, the emulator SHALL initialize an Active continuous recording on the main stream of every configured channel. Each recording SHALL cover the 24 hours ending at a common UTC startup time and continue from that boundary. The shipped main profile SHALL supply Video, Audio and Metadata tracks. Subsequent startups SHALL load the saved archive, preserve its track descriptors and use the normal job resume rules.

#### Scenario: Start with the shipped defaults and a fresh archive

- **WHEN** the server starts with the shipped configuration and no `recording_archive.json`
- **THEN** Recording Control reports one Active job on the main stream of each channel
- **AND** Search reports coverage starting exactly 24 hours before the shared UTC startup time and extending as recording continues, with Replay available across the startup boundary
- **AND** Recording Control and Search report matching Video, Audio and Metadata track identities for the shipped main stream
- **AND** Replay advertises and delivers the synthetic Metadata track within the saved interval

#### Scenario: Restart after an operator stops a job or clears footage

- **WHEN** the server restarts with a saved archive and the same available recording streams after an operator stopped a job or cleared footage
- **THEN** it retains the saved recording and job identities, restores the saved job mode, and preserves the effect of the clear
- **AND** startup adds no historical fill to the saved archive

#### Scenario: Start with initial archive setup disabled

- **WHEN** the configuration disables initial archive setup and no saved archive exists
- **THEN** recording starts with an empty archive ready for explicit recording control

#### Scenario: Load a recording saved before Metadata was associated

- **WHEN** a saved archive contains a Video and Audio recording and the server starts with Metadata newly associated with that recording's profile
- **THEN** the recording retains its saved recording and job tokens, track identities and historical coverage
- **AND** Search excludes that recording from queries requiring a Metadata track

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

### Requirement: Query Replay Control capabilities

The enabled Replay Control service SHALL accept empty SOAP 1.2 `GetServiceCapabilities` requests in the `http://www.onvif.org/ver10/replay/wsdl` namespace at its advertised endpoint using the `PRE_AUTH` access class. The response SHALL contain exactly one Replay `Capabilities` element inside the Replay `GetServiceCapabilitiesResponse`.

#### Scenario: Query capabilities with the Replay default namespace

- **WHEN** a client sends an empty `GetServiceCapabilities` with the Replay namespace declared as its default namespace
- **THEN** the service returns HTTP 200 and a SOAP 1.2 response with unqualified boolean attributes `ReversePlayback="false"` and `RTP_RTSP_TCP="true"` on the Replay `Capabilities` element
- **AND** the response includes the unqualified attribute `SessionTimeoutRange="10 3600"` and omits `RTSPWebSocketUri`

#### Scenario: Query capabilities before authentication

- **WHEN** authentication is enabled and a client sends a valid prefixed Replay request without credentials
- **THEN** Replay returns the same capability values without an authentication challenge, even when the archive has no footage

#### Scenario: Send the operation in a different namespace

- **WHEN** a client sends an operation named `GetServiceCapabilities` in a different service namespace to the Replay endpoint
- **THEN** Replay returns a SOAP Sender fault with the `ter:TagMismatch` subcode

#### Scenario: Send an argument to the empty operation

- **WHEN** a client includes a child element inside Replay `GetServiceCapabilities`
- **THEN** Replay returns a SOAP Sender fault with the `ter:InvalidArgs` subcode

### Requirement: Discover Replay Control capabilities through Device

Device `GetServices` SHALL return the same Replay capabilities as the direct operation for the enabled Replay service when `IncludeCapability` is true.

#### Scenario: Request capabilities in the service listing

- **WHEN** a client sends Device `GetServices` with `IncludeCapability=true` or `1`
- **THEN** the Replay service entry includes its configured client-facing address and a Device `Capabilities` wrapper containing one Replay `Capabilities` element with the same attributes as the direct response

#### Scenario: Request service addresses only

- **WHEN** a client sends Device `GetServices` with `IncludeCapability=false` or `0`
- **THEN** the enabled Replay entry includes its namespace, address and version and omits the capabilities wrapper

#### Scenario: Discover services with Replay disabled

- **WHEN** Replay is disabled and a client requests Device `GetServices` with `IncludeCapability=true`
- **THEN** the service listing omits the Replay entry

### Requirement: Read the Replay configuration

Replay Control SHALL accept an empty SOAP 1.2 `GetReplayConfiguration` request in the Replay service namespace using the `READ_MEDIA` access class. Its response SHALL contain one Replay `Configuration` element with one ONVIF types `SessionTimeout` element of type `xs:duration` reporting the current timeout.

#### Scenario: Read the default using the Replay default namespace

- **WHEN** an authorized client posts an empty `GetReplayConfiguration` using the Replay default namespace before any successful update in this server run
- **THEN** it receives HTTP 200 with `trp:GetReplayConfigurationResponse/trp:Configuration/tt:SessionTimeout` containing `PT60S`, even when the archive has no footage

#### Scenario: Read without the required access

- **WHEN** authentication is enabled and a caller lacks `READ_MEDIA` access
- **THEN** the service rejects the request under the configured ONVIF authentication and authorization policy

### Requirement: Update the Replay configuration

Replay Control SHALL accept SOAP 1.2 `SetReplayConfiguration` with the `ACTUATE` access class and one Replay `Configuration` containing one ONVIF types `SessionTimeout`. It SHALL accept durations equal to a whole number of seconds in the inclusive range 10 to 3600. A successful request SHALL atomically update the running server's timeout and return an empty Replay `SetReplayConfigurationResponse`.

#### Scenario: Round trip an update

- **WHEN** an authorized client sets `tt:SessionTimeout` to `PT1M30S`
- **THEN** it receives HTTP 200 with an empty `trp:SetReplayConfigurationResponse` and subsequent reads return `PT90S`

#### Scenario: Set either advertised boundary

- **WHEN** an authorized client sets `PT10S` or `PT3600S`
- **THEN** the setter succeeds and the getter reports the selected boundary

#### Scenario: Reject an unsupported timeout

- **WHEN** an authorized client submits a structurally valid request containing a duration outside the supported range, a fractional number of seconds, or a calendar-relative duration
- **THEN** Replay returns a SOAP Sender fault with nested subcodes `ter:InvalidArgVal` and `ter:ConfigModify` and retains the previous timeout

#### Scenario: Reject a malformed configuration request

- **WHEN** a caller supplies a wrong namespace, missing or duplicate required elements, an argument to the empty getter, or an invalid duration lexical form
- **THEN** the service returns the applicable ONVIF Sender fault and retains the previous timeout

#### Scenario: Reject a write without the required access

- **WHEN** authentication is enabled and a caller lacks `ACTUATE` access
- **THEN** the service rejects the write under the configured ONVIF authentication and authorization policy and retains the previous timeout

### Requirement: Apply the Replay session timeout

New replay RTSP sessions SHALL use the timeout current at their initial successful SETUP and signal it through the RTSP Session header. The timeout SHALL govern session inactivity and honor RTSP and RTCP keep-alives. Established replay sessions SHALL retain the timeout selected at their initial SETUP. Live sessions SHALL retain their live timeout policy.

#### Scenario: Set up replay before and after a write

- **GIVEN** a replay session has already been established
- **WHEN** an authorized client changes the timeout and starts another replay session
- **THEN** the new replay session advertises and uses the updated timeout, the existing session retains its prior timeout across additional track SETUPs, and live sessions keep their own timeout policy

#### Scenario: Renew or expire an idle replay session

- **WHEN** a replay session receives qualifying RTSP or RTCP keep-alive traffic before its inactivity timeout
- **THEN** it remains usable beyond its original deadline
- **AND** after inactivity exceeds its timeout and session cleanup runs, a request using the expired session identifier receives RTSP `454 Session Not Found`

#### Scenario: Discover the supported timeout range after an update

- **WHEN** the current timeout changes and a client requests Replay capabilities directly or via Device `GetServices` with capabilities included
- **THEN** both responses report the same static lower and upper bounds in seconds

### Requirement: Immediate repositioning during archive replay

During forward archive replay, an aggregate RTSP PLAY with `Require: onvif-replay`, `Immediate: yes`, and a valid absolute `Range: clock=...` SHALL replace the current PLAY on the same established RTSP session and negotiated transports. The server SHALL select the start using the archive coverage rules and return RTSP `200 OK` with the request's CSeq, the existing Session, and RTP-Info for the new playback. The replacement SHALL honor `Rate-Control: no`.

#### Scenario: Jump during UDP video playback

- **GIVEN** a client is receiving replay video over UDP from a recording with Video, Audio, and Metadata, with only Video set up
- **WHEN** the client sends a second PLAY with `Immediate: yes` and an open UTC range beginning five seconds after the original start, after playback has already passed that point
- **THEN** the server returns `200 OK` and replaces the running playback without waiting for the original range to end or requiring another SETUP or a PAUSE
- **AND** video resumes at the synchronization point for the new UTC start using the same session and UDP ports

#### Scenario: Jump during UDP video playback with rate control disabled

- **GIVEN** a recording advertises Video, Audio, and Metadata, and a client has set up only Video over UDP and started a forward PLAY with `Rate-Control: no`
- **WHEN** the client has received footage past the target and sends a second PLAY on the same session with `Rate-Control: no`, `Immediate: yes`, and an open clock range starting at the target
- **THEN** the server returns `200 OK` with `Rate-Control: no`, the existing Session, the matching CSeq, and RTP-Info for Video
- **AND** video starts at the selected synchronization point on the negotiated UDP ports without waiting for the first range to end or requiring another SETUP or a PAUSE

#### Scenario: Jump into a gap with footage later in the range

- **WHEN** a client sends an immediate PLAY with a start in a gap and a bounded range that includes the next fragment
- **THEN** playback begins at that fragment's first synchronization point and ends by the earlier of the fragment boundary and the requested end

#### Scenario: Reject an immediate PLAY with no footage

- **WHEN** a client sends an immediate PLAY with a valid clock range containing no footage
- **THEN** the server returns `457 Invalid Range` and the existing playback continues with its original archive timing and PLAY sequence

### Requirement: RTP discontinuity after immediate repositioning

For each RTP track set up in the replay session, the first packet of the replacement PLAY SHALL carry the ONVIF replay RTP extension with the discontinuity bit set, a synthesized NTP timestamp for the newly selected archive point, and the low byte of the replacement PLAY's CSeq. Subsequent replay extension timestamps SHALL follow the new segment and carry the replacement sequence byte.

#### Scenario: Observe the new segment on interleaved tracks

- **WHEN** a client with multiple interleaved tracks set up sends a valid immediate PLAY
- **THEN** each track switches to its corresponding new archive time with the new CSeq byte and the first packet on that track has `D=1`
- **AND** the response's per-track RTP-Info identifies the new playback and queued old RTP is never stamped as part of the new segment

#### Scenario: Repeat an immediate PLAY

- **WHEN** the client sends another valid immediate PLAY with the same range and a different CSeq
- **THEN** each track delivers a fresh segment with a new first-packet discontinuity and the latest PLAY's sequence byte

#### Scenario: Observe RTP timing after a jump with rate control disabled

- **WHEN** a forward replacement PLAY uses `Rate-Control: no`
- **THEN** the sequence number and RTP timestamp in each RTP-Info entry identify the first packet of the replacement segment on that track
- **AND** the first packet carries `D=1`, the selected archive time, and the low byte of the replacement PLAY's CSeq
- **AND** RTP timestamps reflect synthetic archive sampling times at each track's RTP clock rate, independently of delivery speed

### Requirement: Archive-time ordering across replay tracks

For aggregate forward archive PLAY with `Rate-Control: no`, the server SHALL transmit access units from participating tracks in nondecreasing order of their ONVIF RTP extension archive timestamps. It SHALL preserve per-track RTP order and allow transport-limited delivery faster than real time.

#### Scenario: Audio production outpaces video production

- **WHEN** a client sets up JPEG video and PCMU audio over interleaved TCP and requests an archive range with `Rate-Control: no`
- **THEN** the archive timestamps across delivered audio packets and JPEG access units are nondecreasing, with equal timestamps allowed
- **AND** both tracks deliver their complete selected footage when the client continues reading

#### Scenario: Replay a subset of tracks

- **WHEN** a recording describes several tracks and only a subset is negotiated and available in the selected span
- **THEN** delivery progresses using the participating tracks alone

#### Scenario: Replace PLAY during delivery

- **WHEN** a valid `Immediate: yes` PLAY replaces an active unpaced PLAY
- **THEN** after the successful response, subsequent RTP belongs to the new PLAY and follows its selected archive timestamps and CSeq

### Requirement: Coordinated archive replay completion

For normal completion of an unpaced forward archive PLAY, the server SHALL finish delivering all selected access units on all participating tracks before sending any RTCP BYE caused by completion of that PLAY.

#### Scenario: Audio reaches the selected end before video finishes sending

- **WHEN** the audio producer exhausts its selected range while video access units from that range remain to be sent
- **THEN** video delivery continues through its last selected access unit
- **AND** any normal-completion BYE follows the final media on the shared TCP connection

#### Scenario: A client cancels an active PLAY

- **WHEN** the client tears down or disconnects while media delivery is in progress
- **THEN** the server releases that playback's pending work and other replay sessions continue independently

### Requirement: Read recording options

The enabled Recording Control service SHALL accept SOAP 1.2 `GetRecordingOptions` at its advertised endpoint using `READ_MEDIA`. The request SHALL contain one Recording Control `RecordingToken` of type `tt:RecordingReference`. The operation SHALL resolve the token against the shared archive and return the options for that recording.

#### Scenario: Query an existing recording

- **WHEN** an authorized client sends a token returned by `GetRecordings`
- **THEN** the service returns `trc:GetRecordingOptionsResponse` containing one `trc:Options` with `trc:Job` followed by `trc:Track`
- **AND** `Job` has an unqualified `Spare` attribute and `Track` has unqualified `SpareTotal`, `SpareVideo`, `SpareAudio`, and `SpareMetadata` attributes describing the available capacity
- **AND** the `Job` attribute `CompatibleSources` lists the available local profile tokens that can supply this recording, or is empty when there are no compatible profiles

#### Scenario: Query retained recording identity

- **WHEN** a client queries an existing recording after stopping its job or clearing its footage
- **THEN** the service continues to return options for that recording token

#### Scenario: Query an unknown token

- **WHEN** a schema-valid request contains a token that identifies no recording, including a job token or an empty token
- **THEN** the service returns a SOAP 1.2 fault with `Sender / ter:InvalidArgVal / ter:NoRecording`

#### Scenario: Send invalid recording options input

- **WHEN** an authorized client sends a missing, repeated, wrongly qualified, or structurally invalid token element
- **THEN** the service returns a SOAP Sender fault

#### Scenario: Query without media read permission

- **WHEN** SOAP authentication is enabled and a caller lacks `READ_MEDIA`
- **THEN** the service denies access without returning recording options

### Requirement: Advertise Recording Control capabilities

The enabled Recording Control service SHALL return one Recording Control `Capabilities` element in the Recording Control `GetServiceCapabilitiesResponse` for an empty SOAP 1.2 request using `PRE_AUTH`. Its values SHALL describe the configured simulator's supported operations, encodings, and capacity and remain stable across job and archive changes during that run.

#### Scenario: Read capabilities on an empty or populated archive

- **WHEN** a client requests Recording Control capabilities, including before authentication
- **THEN** `Capabilities` has unqualified attributes `Options="true"`, `DynamicRecordings="true"`, and `DynamicTracks="true"`
- **AND** `Encoding` is a nonempty XML list containing `JPEG` and only audio encodings supported for recording in that server configuration
- **AND** `MaxRate` and `MaxTotalRate` are finite positive simulated limits in kbit/s, with `MaxTotalRate` at least `MaxRate`
- **AND** `MaxRecordings` is an integer-valued capacity of at least one. `MaxRecordings` and `MaxRecordingJobs` reflect the enforced limits and include additional capacity for SOAP-managed recordings and competing jobs

#### Scenario: Discover Recording Control with capabilities requested

- **WHEN** a client sends Device `GetServices` with `IncludeCapability=true` or `1`
- **THEN** the enabled Recording Control entry contains a Device `Capabilities` wrapper with one Recording Control `Capabilities` element whose attribute values match the direct response

#### Scenario: Discover services without Recording Control capability data

- **WHEN** a client requests Device `GetServices` with `IncludeCapability=false` or `0`, or Recording Control is disabled
- **THEN** the enabled Recording Control entry omits its capability wrapper, or the disabled entry is absent

#### Scenario: Discover legacy Recording flags

- **WHEN** a client requests Device `GetCapabilities` with `Category=All` or omits the category
- **THEN** the Recording extension's supported dynamic flags agree with the service capabilities, and Receiver source support reflects the enabled Receiver service

### Requirement: Dynamic recording lifecycle

Recording Control SHALL implement `CreateRecording`, `SetRecordingConfiguration`, and `DeleteRecording` for authorized clients. Recordings SHALL have persistent identities, exist independently of jobs, and expose their saved configuration through Recording Control and the corresponding recording information through Search.

#### Scenario: Create and configure a recording

- **WHEN** a client creates a recording with valid configuration and a slot is available
- **THEN** it receives a new token and the recording appears in `GetRecordings` with its descriptive fields, unlimited initial retention, and default `VIDEO001`, `AUDIO001`, and `META001` tracks with empty descriptions
- **AND** subsequent valid configuration changes persist and are observable through the corresponding read operations

#### Scenario: Delete a recording with jobs and footage

- **WHEN** a client deletes an existing recording
- **THEN** its tracks, jobs and archived history are removed together
- **AND** subsequent reads, new Search operations, and replay requests no longer resolve the deleted recording
- **AND** unrelated recordings retain their identities and footage

#### Scenario: Run out of recording slots

- **WHEN** a client tries to create a recording at capacity
- **THEN** the service returns `Receiver / ter:Action / ter:MaxRecordings` without creating a partial recording

### Requirement: Dynamic track lifecycle

Recording Control SHALL implement `CreateTrack`, `SetTrackConfiguration`, and `DeleteTrack`. Track tokens SHALL be unique within their recording. Video, Audio, and Metadata tracks SHALL retain an independent configuration and timeline. A track SHALL retain its type and encoding compatibility throughout its lifetime.

#### Scenario: Configure and delete a seeded track

- **WHEN** a client changes the description of an existing track and requests a different type in the same setter
- **THEN** the new description is returned on readback and the original track type is preserved
- **WHEN** the client deletes the track
- **THEN** its footage and references are removed and sibling tracks retain their data
- **AND** recording options reflect the freed capacity immediately

#### Scenario: Reuse capacity without resurrecting footage

- **WHEN** a client adds a supported track after releasing a slot
- **THEN** the new track starts without footage and the deleted track token does not resolve
- **AND** `GetRecordingInformation`, `GetMediaAttributes`, archive events, and replay use the tracks and footage applicable to the requested time

#### Scenario: Reject invalid track changes

- **WHEN** a client uses an unknown track token, exceeds track capacity, or submits invalid track configuration
- **THEN** the service returns the applicable `NoTrack`, `MaxTracks`, or `BadConfiguration` SOAP fault and preserves the archive

### Requirement: Recording job lifecycle and priority

Recording Control SHALL implement `CreateRecordingJob`, `SetRecordingJobConfiguration`, and `DeleteRecordingJob` with at least two job slots usable on the same recording in a clean default configuration. Jobs SHALL persist their mode, nonnegative priority, source references, and track mappings. Priority SHALL select the highest-priority Active job independently for each destination track.

#### Scenario: Preempt and resume two jobs on a local profile

- **WHEN** a client creates an Active job on a compatible profile and creates a higher-priority Active job with overlapping destination tracks
- **THEN** only the higher-priority job transfers data on the overlapping tracks, and the lower-priority job reports Idle for those tracks while retaining Active mode
- **WHEN** the higher-priority job is stopped or deleted
- **THEN** the lower-priority job resumes eligible transfers and recorded footage remains available

#### Scenario: Arbitrate disjoint and overlapping mappings

- **WHEN** the two jobs also target different tracks
- **THEN** each job can transfer on its winning tracks and the service reports aggregate Active, Idle, PartiallyActive, or Error based on track and source states
- **AND** explicitly supplied track mappings and priority read back through the job configuration APIs

#### Scenario: Update or delete a job with recorded footage

- **WHEN** a client changes a job's mode, priority or mapping, or deletes the job
- **THEN** winners are recomputed and existing footage is retained
- **AND** trying to change the job's target recording returns `BadConfiguration` and a deleted job token returns `NoRecordingJob`

### Requirement: Receiver recording sources

When Receiver source support is enabled, the server SHALL expose the Receiver endpoint and accept configured Receiver tokens in Recording jobs. A job that requests an automatically created Receiver SHALL return its token and omit the creation flag from readback. Receiver-backed jobs SHALL follow the same per-track priority and capacity rules as profile-backed jobs.

#### Scenario: Connect over the configured transport

- **WHEN** a Receiver is configured for unicast UDP, direct interleaved RTSP/TCP, or RTSP tunneled over HTTP/TCP and its mode calls for a connection
- **THEN** the Receiver uses the selected transport and exposes availability after compatible media arrives

#### Scenario: Configure a scoped IPv6 link-local Receiver URI

- **WHEN** a client supplies a bracketed IPv6 link-local RTSP URI with a numeric zone identifier introduced by `%25` and an explicit port in `CreateReceiver` or `ConfigureReceiver`, such as `rtsp://[fe80::1234%2510]:8555/stream`
- **THEN** the Receiver accepts the URI and retains the address, zone, port, path, and query of the configured target
- **AND** the equivalent unbracketed URI, such as `rtsp://fe80::1234%10:8555/stream`, is accepted for compatibility

#### Scenario: Read back and reuse a scoped IPv6 link-local Receiver URI

- **WHEN** `GetReceiver`, `GetReceivers`, or `CreateReceiver` returns the configuration of a Receiver with a scoped IPv6 link-local RTSP URI
- **THEN** `tt:MediaUri` contains the bracketed IPv6 literal and the `%25` zone delimiter, including when the saved URI uses the unbracketed form
- **AND** the client can use the returned URI in `ConfigureReceiver` to select the same address, zone, port, path, and query

#### Scenario: Start recording from a scoped IPv6 link-local source

- **WHEN** a client configures an existing Receiver with `AlwaysConnect`, `RTP-Unicast`, `RTSP`, and a scoped IPv6 link-local RTSP URI in either accepted form
- **THEN** `ConfigureReceiver` succeeds and the Receiver attempts to connect over direct interleaved RTSP/TCP using the corresponding local interface
- **AND** if the interface cannot be resolved or the source is unreachable, the Receiver reports a connection failure
- **WHEN** an Active recording job uses that Receiver and compatible media arrives
- **THEN** the job reports Active or PartiallyActive, eligible tracks add searchable footage, and a matching PullPoint subscription receives a `RecordingConfig/JobState` change for the job

#### Scenario: Reject a malformed Receiver media address

- **WHEN** `ConfigureReceiver` supplies an invalid IPv6 literal, a malformed zone identifier, or an invalid port
- **THEN** the server returns `Sender/InvalidArgVal/BadConfiguration` and retains the previously committed Receiver configuration

#### Scenario: Configure and share an automatically created Receiver

- **WHEN** a client creates an Idle job with automatic Receiver creation, configures that Receiver with a reachable compatible RTSP source, and activates the job
- **THEN** the job transfers eligible tracks once the source is available
- **WHEN** a higher-priority Active job on the same Receiver targets the same tracks
- **THEN** it preempts the first job
- **WHEN** the client deletes the higher-priority job
- **THEN** the first job can resume and the Receiver still exists
- **AND** the auto-created Receiver is removed when its last job reference is deleted, while a manually created Receiver survives job removal

#### Scenario: Receiver loses its stream

- **WHEN** a configured Receiver can no longer supply a destination track
- **THEN** Recording job state reflects the source failure and the affected track supplies no new footage while the source is unavailable

#### Scenario: Observe Receiver connection events

- **WHEN** a Receiver changes connection state or fails to establish a connection
- **THEN** the Event service publishes the applicable `Receiver/ChangeState` or `Receiver/ConnectionFailed` event with the normative field types and Receiver identity
- **AND** topic discovery exposes both message descriptions and PullPoint delivers matching notifications

#### Scenario: Record from the default auto-created Receiver

- **WHEN** a client auto-creates a Receiver without supplying a source token
- **THEN** the Receiver has an `AutoConnect` configuration pointing to the emulator's synthetic live RTSP source and the job readback identifies the Receiver
- **WHEN** the client activates the job without reconfiguring the Receiver
- **THEN** job state reaches Active or PartiallyActive within the connection window when compatible media arrives and eligible tracks begin recording
- **AND** a higher-priority job sharing that Receiver preempts overlapping tracks, and removing it allows the lower-priority job to resume

#### Scenario: Stop Receiver-backed recording

- **WHEN** the only recording job consuming a reachable Receiver is set to Idle or deleted
- **THEN** the job stops adding footage and its existing footage remains searchable
- **AND** an `AutoConnect` Receiver disconnects when demand ends, while a manually managed `AlwaysConnect` Receiver can continue receiving without adding footage for the stopped job
- **WHEN** the Receiver mode instead changes to `NeverConnect` during recording
- **THEN** the Receiver disconnects and no affected track continues to report Active or add footage from that Receiver

#### Scenario: Apply a compatible media change during recording

- **WHEN** a client reconfigures a Receiver to another reachable stream with compatible encoding and changed media attributes
- **THEN** eligible tracks resume using the newly observed media attributes
- **AND** previous footage retains its archived attributes

### Requirement: Recording Control SOAP errors and access

The service SHALL use SOAP 1.2 with a valid content type for Recording Control responses and operation faults. Reads SHALL use their specified access classes and mutations SHALL use ACTUATE. Request and response names, child elements, token types, actions, and fault codes SHALL follow the applicable WSDL and Recording Control specification.

#### Scenario: Reject invalid or unauthorized mutations

- **WHEN** a client sends invalid qualified input, references an unknown object, exceeds a capacity limit, or lacks permission
- **THEN** the response contains the applicable SOAP fault and the request leaves persisted state unchanged

#### Scenario: Successful deletion is a SOAP response

- **WHEN** an authorized client sends a valid `DeleteTrack` or `DeleteRecordingJob` for an existing object
- **THEN** the response contains the corresponding empty operation response element and a SOAP content type

### Requirement: Recording Control change notifications

The Event service SHALL expose the applicable Recording Control topics and publish lifecycle, configuration, job state, and applicable track-data deletion notifications with their ONVIF field types and identities after committing the changes.

#### Scenario: Observe committed lifecycle changes

- **WHEN** a subscriber listens for recording and track creation and deletion, configuration updates, or job state transitions
- **THEN** it receives the applicable messages with tokens and data matching the committed operation
- **AND** a rejected or unsaved mutation does not emit a success notification

#### Scenario: Observe direct and implicit track lifecycle changes

- **WHEN** a recording is created or deleted with tracks, or an individual track is directly created or deleted
- **THEN** one `CreateTrack` or `DeleteTrack` message is emitted per affected track with the actual `RecordingToken` and `TrackToken`
- **AND** recording creation or deletion emits the corresponding `CreateRecording` or `DeleteRecording` with its `RecordingToken`
- **AND** these notifications are transient and omit `PropertyOperation`

#### Scenario: Receive a typed configuration change

- **WHEN** an authorized client commits an actual change to a recording, track or job configuration
- **THEN** the corresponding `RecordingConfig/RecordingConfiguration`, `RecordingConfig/TrackConfiguration` or `RecordingConfig/RecordingJobConfiguration` notification carries the committed configuration in a `tt:ElementItem` named `Configuration`
- **AND** its only payload child is respectively `tt:RecordingConfiguration`, `tt:TrackConfiguration` or `tt:RecordingJobConfiguration` in the ONVIF schema namespace
- **AND** its source identifies the recording, the recording and track, or the job respectively
- **AND** discovery describes the corresponding payload type and marks these notifications as transient, and the messages omit `PropertyOperation`

#### Scenario: Distinguish job configuration and job state changes

- **WHEN** a successful job update changes both the saved configuration and effective job state
- **THEN** the appropriate topic subscriptions receive the job configuration event and the `JobState` property change independently
- **AND** repeating the same effective configuration emits no additional configuration event

#### Scenario: Describe and initialize a job-state property

- **WHEN** a client queries event properties and subscribes to an existing recording job's `RecordingConfig/JobState` property or requests synchronization
- **THEN** topic discovery declares the `RecordingJobToken` source, the string `State` data item and the `Information` element item of type `tt:RecordingJobStateInformation`
- **AND** the initialized notification identifies the job and carries its aggregate state plus exactly one `tt:ElementItem` named `Information` containing a `tt:RecordingJobStateInformation` child

#### Scenario: Report start, stop and deletion

- **WHEN** a subscribed client observes a job become active, become idle or get deleted
- **THEN** the notification uses the applicable Initialized, Changed or Deleted property operation and carries the same payload QName
- **AND** the payload matches the corresponding job state, including its recording token, source and per-track states where present
- **AND** a deletion carries the last state of the removed property and subsequent snapshots omit that job

### Requirement: PullPoint topic selection

The Event service SHALL apply each subscription's topic expression to live notifications, initial property state and property resynchronization. Nonmatching notifications SHALL leave the subscription's queue, loss accounting, pending pull and message limit unaffected. An omitted Filter SHALL select all topics.

#### Scenario: Match a topic by namespace and path

- **WHEN** a client supplies a WS-Topics Concrete expression for a single topic or an ONVIF ConcreteSet expression for exact paths, alternatives or subtrees
- **THEN** the subscription receives notifications matching the expression by namespace URI and topic path, including when the client uses a different prefix from the server
- **AND** other subscriptions continue to receive notifications according to their own filters

#### Scenario: Apply the same selection throughout the subscription

- **WHEN** a restricted subscriber initializes, calls `SetSynchronizationPoint` or recovers property state after queue overflow
- **THEN** it receives only matching property states with `PropertyOperation="Initialized"`
- **AND** synchronization preserves queued matching transient events
- **AND** renewal retains the same filter

### Requirement: PullPoint topic filter validation

The Event service SHALL advertise the supported topic-expression dialects and SHALL report the absence of an optional message-content filter dialect with a single empty URI. It SHALL validate the filter before creating the subscription and report invalid or unsupported filters using the applicable Events WSDL faults.

#### Scenario: Reject an unusable filter

- **WHEN** a client subscribes with a malformed topic expression, an unsupported topic dialect, a valid expression selecting no supported topic, or unsupported filter content
- **THEN** the response uses the applicable SOAP fault for that condition
- **AND** the request allocates no PullPoint and returns no subscription reference

### Requirement: PullMessages client timeout

The Event service SHALL use the supported `Timeout` duration in each `PullMessages` request as the maximum time to wait for matching notifications. It SHALL return available notifications up to `MessageLimit` and retain queued notifications that exceed that response limit.

#### Scenario: An empty pull expires at the requested time

- **WHEN** a client sends `Timeout=PT20S` and `MessageLimit=1` on an active PullPoint and no matching notification becomes available
- **THEN** the service returns a successful `PullMessagesResponse` at the requested deadline, subject to normal scheduling and transport latency
- **AND** the response contains zero `NotificationMessage` elements and valid UTC `CurrentTime` and `TerminationTime` fields
- **AND** saved `PullPoint.Timeout` and `IgnoreClientsTimeout` values do not override the request

#### Scenario: A notification is available before expiry

- **WHEN** a matching notification is queued at the start of a pull or arrives before the requested deadline
- **THEN** the service promptly responds with available matching notifications, up to `MessageLimit`
- **AND** the next pull can retrieve any remaining notifications in queue order

#### Scenario: Poll without waiting

- **WHEN** a client submits a valid request with `Timeout=PT0S`
- **THEN** the service immediately returns available matching notifications up to the requested limit, or an empty response if none are queued

### Requirement: PullMessages timeout validation

The Event service SHALL accept non-negative fixed XML Schema durations from zero through 60 seconds inclusive, including equivalent forms and fractional seconds. It SHALL reject unusable timeouts with a SOAP fault before starting a wait.

#### Scenario: Use a fractional or equivalent duration

- **WHEN** a client requests `PT0.5S`, `PT60S`, or `PT1M`
- **THEN** the service accepts the duration and uses that duration for the pull

#### Scenario: Reject an unusable duration

- **WHEN** `Timeout` is missing, malformed, negative, or contains a nonzero year or calendar-month component
- **THEN** the service returns a SOAP Sender fault and leaves the active subscription and its queued notifications available for a subsequent valid pull

#### Scenario: Report the server limit

- **WHEN** a fixed non-negative timeout exceeds 60 seconds
- **THEN** the SOAP fault includes the Events WSDL `PullMessagesFaultResponse` detail with `MaxTimeout=PT60S` and the supported `MaxMessageLimit`
- **AND** a supported timeout combined with a positive `MessageLimit` above the server's deliverable batch size succeeds with up to the supported number of available notifications

### Requirement: Recording job-state polling with a single-message limit

The Event service SHALL deliver matching committed recording job-state changes through sequential `PullMessages` requests with a single-message limit, including when older notifications are already queued.

#### Scenario: Observe the recording job change using the A.62 polling pattern

- **WHEN** a client subscribes before a recording job with one source transitions to Active, PartiallyActive, or Idle and polls with `Timeout=PT20S` and `MessageLimit=1`
- **THEN** successive valid responses allow the client to find a `tns1:RecordingConfig/JobState` notification with `PropertyOperation="Changed"`, the job's `RecordingJobToken` source item, and the expected `State` data item
- **AND** the notification's `UtcTime` represents the committed state transition and remains consistent across delivery delays
- **AND** its typed `Information` payload reports the same expected state in the aggregate and in the single source, with the actual per-track states
