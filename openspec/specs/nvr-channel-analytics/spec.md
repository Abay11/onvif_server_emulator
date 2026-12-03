# nvr-channel-analytics Specification

## Purpose

Allow NVR channels to simulate independently configured analytics engines and detectors and identify their output to clients.

## Requirements

### Requirement: Per-channel analytics inventory

Each channel SHALL support a configurable set of analytics modules and detector types, which can be empty. Analytics queries addressed by configuration token SHALL report the supported and configured items for that configuration. Rule mutations SHALL enforce the allowed types and dependencies of the addressed configuration.

#### Scenario: Advertise different analytics capabilities

- **WHEN** a client queries the analytics configurations of a motion-only channel and a license-plate recognition channel
- **THEN** supported rule and module lists reflect each configuration's capabilities and configured lists contain its own items

#### Scenario: Submit an unavailable rule type

- **WHEN** a client tries to create a license-plate recognition rule on the motion-only channel
- **THEN** the service returns the applicable fault and preserves both channels' rules

### Requirement: Independent detector operation

The admin WebUI SHALL allow administrators to select a channel, edit its rules using its source geometry, manage detector enablement and automatic generation settings, and trigger an enabled detector once. Detector controls, alarms, counts, and object history SHALL be isolated by source and, where applicable, analytics configuration and rule.

#### Scenario: Run the same detector type on one channel

- **WHEN** two channels have enabled instances of the same detector type and an administrator runs the first manually
- **THEN** only the first channel's selected detector runs and only its event and detector state can change as a result

#### Scenario: Disable automatic generation independently

- **WHEN** an administrator disables automatic generation for a detector on one channel
- **THEN** the detector on the other channel continues according to its own settings

### Requirement: Source identity in analytics output

Analytics notifications SHALL identify the originating channel through the applicable ONVIF source fields. RTSP metadata configured for a profile SHALL respect its source, analytics configuration and filters. Property synchronization SHALL preserve source identity for each reported property.

#### Scenario: Keep analytics separate when profiles share JPEG video

- **WHEN** two live profiles share encoded video and a detector on the first channel publishes an event and scene
- **THEN** PullPoint identifies the first channel as the source and the second channel's metadata stream contains neither the first channel's event nor its scene

### Requirement: Analytics module option discovery

The Analytics service SHALL return the option entries applicable to the addressed analytics configuration. An optional module Type QName SHALL restrict the result by namespace URI and local name. Each option SHALL identify its module type and parameter name and SHALL omit RuleType.

#### Scenario: Query all options or filter them by type

- **WHEN** a client queries a tracker-enabled configuration with no Type and repeats the query with the ObjectTracker Type bound by a local namespace declaration
- **THEN** both SOAP 1.2 responses include the tracker likelihood range and the filtered entries match the corresponding entries in the complete response

#### Scenario: Query a supported module type without constraints

- **WHEN** a client queries options for an available type with no advertised constraints, or queries all options for a configuration with no modules
- **THEN** the service returns a successful SOAP response with an empty options list

#### Scenario: Reject an unknown configuration or module type

- **WHEN** a client requests options for an unknown configuration or supplies an unknown or unavailable module Type
- **THEN** the service returns the SOAP fault `ter:InvalidArgVal/ter:NoConfig` or `ter:InvalidArgVal/ter:TypeNotExistent`, respectively

### Requirement: Persistent analytics module parameter updates

The Analytics service SHALL support partial updates to installed modules identified by configuration token and instance name. A batch SHALL commit atomically, preserving omitted parameters. The committed values SHALL survive a restart and agree across Analytics, Media and Media2 configuration reads.

#### Scenario: Update the tracker parameters through SOAP

- **WHEN** an authorized client updates the ObjectTracker's `ClassificationLikelihood` (an `xs:float` constrained to [0, 1]) or `IncludeBodyDescriptor` (an `xs:boolean` with no options entry)
- **THEN** the service returns a SOAP success response and subsequent configuration reads return the new value and the previous value of the omitted parameter
- **AND** subsequent live tracker metadata uses the updated classification likelihood or body descriptor setting for that configuration only, including when another configuration shares the source

#### Scenario: Reject a failed batch

- **WHEN** any mutation entry contains an invalid parameter, unknown module name, or attempted type change, or the configuration cannot be saved
- **THEN** the service returns the applicable SOAP fault and the entire batch leaves persisted values, configuration reads and live behavior at their pre-request state

### Requirement: Fixed analytics module lifecycle and capabilities

The service SHALL expose the built-in scene modules as fixed instances. Analytics module and module options capabilities SHALL accurately describe the implemented interface in Analytics and Device capability responses.

#### Scenario: Try to add or remove a fixed module

- **WHEN** an authorized client attempts to create a fixed type supported by the addressed configuration or delete one of its installed fixed instances
- **THEN** the service returns the SOAP Sender fault `ter:Action/ter:FixedModules` and preserves the configuration

#### Scenario: Discover implemented module support

- **WHEN** a client queries Analytics capabilities or discovers the service through Device
- **THEN** the applicable capabilities advertise module and module options support and the fixed ObjectTracker description reports a one-instance limit through `maxInstances=1`
