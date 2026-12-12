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

### Requirement: Scene analytics enabled in shipped metadata configurations

The shipped `MetadataToken0` and `MetadataToken1` metadata configurations SHALL enable scene analytics. The shipped channel catalog SHALL expose scene analytics on the main profile's live RTSP metadata track at startup.

#### Scenario: Receive scene metadata on first startup

- **WHEN** the server starts with the shipped channel catalog and a client opens the main profile's live RTSP metadata track without changing metadata settings
- **THEN** the client receives ObjectTracker scene frames
- **AND** Media and Media2 report `tt:Analytics=true` for both shipped metadata configurations

### Requirement: Live ObjectTracker geometry updates

For an active synthetic track, live RTSP metadata selecting ObjectTracker SHALL receive fresh scene observations at a nominal 200 ms interval, independently of the Line Detector interval. Observations SHALL use the same ObjectId for the object's lifetime, carry the UTC sample time, and describe the current normalized bounding box and center.

#### Scenario: Follow a moving object with the default detector interval

- **GIVEN** a live profile with analytics metadata enabled and ObjectTracker selected, and the Line Detector interval set to 30 seconds
- **WHEN** a client receives observations during a moving portion of the synthetic track between Line Detector samples
- **THEN** it receives successive `tt:Frame` observations with `Source="ObjectTracker"` and increasing `UtcTime` at the nominal tracker cadence
- **AND** the same ObjectId appears with distinct bounding boxes and corresponding centers within that interval

#### Scenario: Keep tracking with automatic Line Detector notifications disabled

- **WHEN** automatic Line Detector notifications are disabled for a channel while a client receives its ObjectTracker metadata
- **THEN** fresh tracker observations continue at the nominal cadence and automatic Line Detector notifications are suppressed for that channel

#### Scenario: Apply live metadata profile selection

- **WHEN** profiles for different sources or analytics configurations receive live metadata, and one profile excludes ObjectTracker
- **THEN** each eligible profile receives tracker observations scoped to its own source and analytics configuration, and the excluded profile receives zero ObjectTracker frames

### Requirement: Independent tracker publication and rule sampling

Additional ObjectTracker observations SHALL leave the configured detector schedules and manual trigger behavior intact. When a line-crossing notification is produced for an observation delivered by ObjectTracker, the notification and frame SHALL use the same ObjectId and sample UtcTime.

#### Scenario: Sample configured rules while live tracker observations continue

- **WHEN** a channel with active tracking reaches its configured automatic rule sample or an administrator manually runs its Line Detector
- **THEN** the rule sample is evaluated once through its existing trigger path
- **AND** any resulting line-crossing notification carries the ObjectId and UtcTime of the corresponding tracker frame
- **AND** tracker-only updates between rule samples generate zero Line Detector, Line Counting, or Field Detector notifications and leave those rules' state intact

#### Scenario: Select ObjectTracker and both recognition modules

- **WHEN** a live profile selects ObjectTracker, LicensePlateRecognition and FaceRecognition with the configured recognition schedules
- **THEN** each recognition module continues to publish on its existing observation schedule alongside the faster ObjectTracker frames
