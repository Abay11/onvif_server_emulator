# Spec Delta

## ADDED Requirements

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
