# Spec Delta

## ADDED Requirements

### Requirement: Read Digital Input configuration options

DeviceIO SHALL accept SOAP 1.2 `GetDigitalInputConfigurationOptions` on `POST /onvif/deviceio_service` under `READ_SYSTEM`. The operation SHALL accept an optional `Token` in the DeviceIO namespace and use the running Digital Input inventory to resolve any supplied token. The query SHALL have no side effects on the device.

#### Scenario: Query an existing input using Digest authentication

- **GIVEN** `GetDigitalInputs` lists `digital_input0`
- **WHEN** a caller with valid HTTP Digest credentials and `READ_SYSTEM` access queries that token using the default DeviceIO XML namespace and `Content-Type: application/soap+xml; charset=utf-8`
- **THEN** DeviceIO returns HTTP 200 with a DeviceIO `GetDigitalInputConfigurationOptionsResponse` containing one `DigitalInputOptions` element with two DeviceIO `IdleState` elements valued `open` and `closed`

#### Scenario: Query generic options

- **WHEN** an authorized caller omits `Token`
- **THEN** DeviceIO returns both generic idle-state options, including on a device with zero running inputs

#### Scenario: Query a token outside the running inventory

- **WHEN** an authorized caller supplies a well-formed token that does not identify a running input, including a removed input
- **THEN** DeviceIO returns a SOAP Sender fault with the ONVIF subcodes `ter:InvalidArgVal` and `ter:NoConfig`

#### Scenario: Reject invalid request arguments

- **WHEN** an authorized caller sends duplicate `Token` elements or supplies one in the wrong namespace
- **THEN** DeviceIO returns the applicable SOAP request fault

#### Scenario: Deny an unauthorized options query

- **WHEN** authentication is enabled and a caller lacks `READ_SYSTEM` access
- **THEN** the configured authentication and authorization policy rejects the request before any options are returned

### Requirement: Set Digital Input idle states

DeviceIO SHALL accept SOAP 1.2 `SetDigitalInputConfigurations` on `POST /onvif/deviceio_service` under `ACTUATE`. The operation SHALL accept one or more DeviceIO `DigitalInputs` elements identified by an unqualified `token` attribute. The optional unqualified `IdleState` attribute SHALL accept `open` or `closed`. DeviceIO SHALL persist the entire update atomically and return the configured idle states through `GetDigitalInputs`.

#### Scenario: Set the idle state using Digest authentication

- **GIVEN** `GetDigitalInputs` lists `digital_input0`
- **WHEN** a caller with valid HTTP Digest credentials and `ACTUATE` access sends `DigitalInputs token="digital_input0" IdleState="open"` in the default DeviceIO namespace with `Content-Type: application/soap+xml; charset=utf-8`
- **THEN** DeviceIO returns HTTP 200 with an empty DeviceIO `SetDigitalInputConfigurationsResponse` element
- **AND** subsequent `GetDigitalInputs` responses include `IdleState="open"` for that token

#### Scenario: Save multiple idle states

- **WHEN** an authorized client updates several existing inputs in one valid request
- **THEN** all changes take effect together and are visible through `GetDigitalInputs` after restart
- **AND** an entry with omitted `IdleState` keeps its previous value

#### Scenario: Read a configuration saved before idle-state support

- **WHEN** the server loads a saved input without an idle-state field
- **THEN** that input uses and reports `open`

#### Scenario: Reject an invalid batch

- **WHEN** an authorized client submits a batch containing an unknown input token or invalid settings
- **THEN** a SOAP Sender fault returns `ter:InvalidArgVal / ter:NoConfig` for an unknown token or `ter:InvalidArgVal / ter:SettingsInvalid` with the offending token for invalid settings, including a duplicate token
- **AND** the batch leaves all input settings and states unchanged and emits no input events

#### Scenario: Deny an unauthorized configuration change

- **WHEN** authentication is enabled and a caller lacks `ACTUATE` access
- **THEN** the configured authentication and authorization policy rejects the request before applying any changes

## MODIFIED Requirements

### Requirement: Virtual relay contacts drive selected inputs

The administrator SHALL be able to save zero or more input links for each relay. The effective contact of a wired input SHALL be closed while any linked physical contact is closed. A wired input SHALL be active while the effective contact differs from its configured idle state or a manual pulse is in progress. Automatic input simulation SHALL apply only while the input is unwired. Committed link and polarity changes SHALL recompute state immediately.

#### Scenario: Drive multiple inputs from one relay

- **GIVEN** one normally open relay is linked to two of three inputs configured with `IdleState="open"`
- **WHEN** a SOAP command closes and then opens the relay
- **THEN** both linked inputs activate and release with the contact
- **AND** the unlinked input shows no change caused by the command

#### Scenario: Release one of multiple closed contacts

- **GIVEN** an input configured with `IdleState="open"`
- **WHEN** one linked relay opens with another contact to the same input still closed
- **THEN** that input stays active with no duplicate notification

#### Scenario: Wire an already closed contact

- **GIVEN** an inactive input configured with `IdleState="open"`
- **WHEN** the administrator saves a link from an already closed relay to the input
- **THEN** the input becomes active and publishes a state change without another relay command

#### Scenario: Change the idle polarity of a wired input

- **GIVEN** a wired input is active because its effective contact is closed and its idle state is open
- **WHEN** an authorized client sets its idle state to `closed` with no manual pulse in progress
- **THEN** the input becomes inactive and matching PullPoint and RTSP metadata subscribers each receive the effective logical transition
- **AND** repeating the same setting produces no duplicate notification
- **AND** the input becomes active when all linked contacts open

### Requirement: Discover and operate device I/O through ONVIF

DeviceIO SHALL expose Digital Input and Relay inventories, Digital Input options and settings, and relay options, settings and actuation. Device Management SHALL expose the applicable compatibility relay operations against the same tokens, settings and state. Applicable capability fields SHALL reflect the running inventory. DeviceIO SHALL advertise support for Digital Input idle-state configuration.

#### Scenario: Enumerate the same device from both endpoints

- **WHEN** an authorized client reads DeviceIO capabilities directly and through Device GetServices with capabilities, reads Device GetCapabilities, and enumerates available ports
- **THEN** all applicable counts match the running inventory and both relay lists return the same tokens and settings
- **AND** a zero count has an empty list rather than placeholder ports
- **AND** both DeviceIO capability responses report `DigitalInputOptions=true`

#### Scenario: Configure and actuate a relay across endpoints

- **WHEN** an authorized client sets a relay's normally closed idle state using one service and actuates the token using the other
- **THEN** the idle state and relay mode determine the physical contact, which drives the WebUI and wired inputs
- **AND** a monostable relay returns to its configured idle state after its advertised delay, while a bistable relay retains the commanded state

#### Scenario: Reject a relay command

- **WHEN** a SOAP request supplies an unknown relay token, invalid relay settings or insufficient permissions
- **THEN** it receives the applicable SOAP fault without changing state, settings, or notifications
