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

Recording Control, Recording Search and Replay Control SHALL refer to the same recordings, jobs, sources, tracks and UTC intervals. A stopped recording SHALL retain its searchable archive. Job mode changes supported by SOAP SHALL be reflected in the WebUI.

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

### Requirement: Replay start selection in a recording gap

Forward Replay SHALL start at the requested time's synchronization point when coverage exists. For an explicit clock start in a gap, it SHALL select the first synchronization point of the next recorded fragment when it lies within the requested range. A PLAY with no footage available within its range SHALL return RTSP `457 Invalid Range`.

#### Scenario: Start between two recordings

- **WHEN** a client issues forward PLAY starting in a gap and the next recorded fragment is within the requested range
- **THEN** the session starts at the next fragment and RTP timestamps identify the archived footage at that start

#### Scenario: The range ends before the next recording

- **WHEN** the requested range is wholly inside a gap or starts after all available footage
- **THEN** PLAY returns `457 Invalid Range` and sends no RTP for that request
