# Spec Delta

## MODIFIED Requirements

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

### Requirement: Recording Control change notifications

The Event service SHALL expose the applicable Recording Control topics and publish lifecycle, configuration, job state, and applicable track-data deletion notifications with their ONVIF field types and identities after committing the changes.

#### Scenario: Observe committed lifecycle changes

- **WHEN** a subscriber listens for recording and track creation and deletion, configuration updates, or job state transitions
- **THEN** it receives the applicable messages with tokens and data matching the committed operation
- **AND** a rejected or unsaved mutation does not emit a success notification

#### Scenario: Describe and initialize a job-state property

- **WHEN** a client queries event properties and subscribes to an existing recording job's `RecordingConfig/JobState` property or requests synchronization
- **THEN** topic discovery declares the `RecordingJobToken` source, the string `State` data item and the `Information` element item of type `tt:RecordingJobStateInformation`
- **AND** the initialized notification identifies the job and carries its aggregate state plus exactly one `tt:ElementItem` named `Information` containing a `tt:RecordingJobStateInformation` child

#### Scenario: Report start, stop and deletion

- **WHEN** a subscribed client observes a job become active, become idle or get deleted
- **THEN** the notification uses the applicable Initialized, Changed or Deleted property operation and carries the same payload QName
- **AND** the payload matches the corresponding job state, including its recording token, source and per-track states where present
- **AND** a deletion carries the last state of the removed property and subsequent snapshots omit that job
