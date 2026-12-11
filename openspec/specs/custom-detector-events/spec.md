# custom-detector-events Specification

## Purpose

Let administrators configure and generate synthetic ONVIF events for testing how clients discover, filter, and interpret custom topics and payloads.

## Requirements

### Requirement: Custom detector management

The Detectors page SHALL let an administrator create, edit, delete, enable, and disable custom detectors. The system SHALL apply successful saves immediately and restore saved definitions and controls after restart. Invalid, stale, unauthorized, or failed writes SHALL leave the saved configuration and active behavior unchanged.

#### Scenario: Save and restore a detector

- **WHEN** an administrator saves a new detector, edits its settings, and restarts the server
- **THEN** the saved detector and its last settings are visible in the WebUI and usable after restart

#### Scenario: Reject an invalid or conflicting save

- **WHEN** an administrator saves an invalid definition or an edit based on an outdated version, or persistence fails
- **THEN** the WebUI reports the cause, preserves the draft, and the server continues using the last committed definition

#### Scenario: Require administrator access

- **WHEN** a caller without an enabled administrator session tries to read or mutate the custom detector configuration through the WebUI API
- **THEN** the API refuses access and no detector is changed or triggered

### Requirement: Select or enter a parent topic

The WebUI SHALL let administrators select an available topic branch or type a concrete `ParentTopic` path. It SHALL show the full topic formed from the parent and the event name. New topics SHALL belong to the emulator's custom namespace and use WS-Topics rules for extending an existing branch.

#### Scenario: Extend a standard branch

- **WHEN** an administrator selects an existing extendable ONVIF branch and enters a valid event name
- **THEN** the saved topic retains the selected parent path and uses a custom namespace QName for the added extension

#### Scenario: Enter a custom branch manually

- **WHEN** an administrator types a valid custom parent path absent from the topic picker
- **THEN** the system accepts that path and advertises the event under the new branch

#### Scenario: Reject an invalid path or collision

- **WHEN** a path contains an unknown namespace, a filter expression, an unsupported foreign branch, a final parent, or a duplicate topic
- **THEN** the server rejects the save with a topic field error

### Requirement: Static and bound event sources

Each `Source` field SHALL accept a fixed string or a binding to the identity of an existing channel, video source, analytics configuration, or analytics rule. The system SHALL validate bindings against the active inventory and use the selected identity when generating an event.

#### Scenario: Mix fixed and instance-bound fields

- **WHEN** an administrator saves an event with a fixed source field and an analytics rule binding
- **THEN** the notification contains the fixed value and the selected rule name, and the binding identifies the rule by its analytics configuration as well as by name

#### Scenario: Preserve originating channel and configuration

- **WHEN** a detector bound to a channel and analytics configuration generates an event
- **THEN** configured RTSP metadata for an unrelated channel or analytics configuration does not carry the event

#### Scenario: A bound instance becomes unavailable

- **WHEN** a saved detector refers to a rule or other source that can no longer be resolved
- **THEN** the WebUI identifies the unresolved binding, and manual and automatic generation produce no notification until the binding is valid again

### Requirement: Typed event data

Each `Data` field SHALL use `xs:int`, `xs:boolean`, `xs:double`, or `xs:string` and independently accept a fixed value or random generation. Random numeric fields SHALL use an inclusive range. Random booleans and strings SHALL select from their configured allowed values. The server SHALL validate every field and serialize each value according to its declared XSD type.

#### Scenario: Generate mixed data in one notification

- **WHEN** a detector has a fixed string, a random signed 32-bit integer, a random finite double, and a random boolean
- **THEN** the notification contains the original string and valid XSD lexical values within each configured range or set

#### Scenario: Preserve boundary values and XML text

- **WHEN** an administrator uses equal numeric bounds, a one-item allowed set, or a string containing XML-sensitive characters or whitespace
- **THEN** the event carries the sole permitted numeric or list value and the parsed XML preserves the string

#### Scenario: Reject incompatible data

- **WHEN** a field has an invalid or unsupported type or value, inverted bounds, a non-finite numeric bound, an empty allowed set, or a duplicate name within its item list
- **THEN** the server rejects the definition and reports the affected field

### Requirement: Manual and automatic custom events

An enabled custom detector SHALL publish one transient event per successful manual run and one per automatic interval when automatic generation is enabled. Both modes SHALL use the same event delivery path. Disabling automatic generation SHALL preserve manual execution. Disabling or deleting the detector SHALL stop new generation.

#### Scenario: Run a detector with automatic generation off

- **WHEN** an administrator triggers an enabled detector with automatic generation off
- **THEN** one event reaches matching subscribers and the event journal, and no timer starts

#### Scenario: Control automatic generation independently

- **WHEN** two custom detectors have automatic generation enabled and an administrator disables or deletes one
- **THEN** that detector stops publishing new events and the other detector continues at its configured interval

#### Scenario: Synchronize a PullPoint

- **WHEN** a client creates a PullPoint or asks for property synchronization
- **THEN** the service does not synthesize a property snapshot for custom detectors, and published custom notifications omit `PropertyOperation`

### Requirement: Discover and filter custom topics

`GetEventProperties` SHALL advertise each saved custom topic and its `Source` and `Data` definitions in both response modes, including when generation is disabled. Advertised topic paths, item names and type QNames SHALL agree with emitted notifications. The dynamic topic set SHALL be reported as non-fixed.

#### Scenario: Discover and subscribe to a new topic

- **WHEN** a client calls `GetEventProperties` after a detector is saved and subscribes using the returned topic with its own prefix bound to the same namespace URI
- **THEN** it receives that detector's matching notification with the advertised fields and values, and unrelated notifications are excluded

#### Scenario: Update the discovered definition

- **WHEN** an administrator changes a topic or its field definitions, or deletes the detector
- **THEN** the next `GetEventProperties` reflects the committed change and removed topics cease to be advertised or accepted by new exact subscriptions

#### Scenario: Preserve configured response content

- **WHEN** `GetEventProperties` uses a configured response file containing built-in or configured topics
- **THEN** the response includes those topics and merges the current custom topics with valid namespaces and message descriptions
