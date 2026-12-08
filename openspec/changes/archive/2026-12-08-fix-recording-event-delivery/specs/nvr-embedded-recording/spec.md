# Spec Delta

## ADDED Requirements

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

## MODIFIED Requirements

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
