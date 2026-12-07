# Spec Delta

## MODIFIED Requirements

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

## ADDED Requirements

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
