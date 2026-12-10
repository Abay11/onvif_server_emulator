# onvif-ptz-control Specification

## Purpose

Provide stateful control of simulated PTZ units through ONVIF profiles and expose consistent position, operation and event information to clients and future OSD consumers.

## Requirements

### Requirement: Discover usable PTZ nodes and coordinate spaces

The PTZ service SHALL expose the active nodes, configurations, options, and capabilities consistently with Device service advertisement. Each node SHALL advertise only implemented spaces, accessories, home behavior, presets and tours. The bundled PTZ node SHALL support ONVIF generic pan/tilt and zoom spaces for absolute position, relative translation, continuous velocity, and speed.

#### Scenario: Discover the bundled node

- **WHEN** a client follows a bundled profile's PTZ configuration to its node and configuration options
- **THEN** the node advertises generic pan/tilt and zoom position, translation, velocity, and speed spaces with their applicable ranges
- **AND** default spaces, speed, timeout, axis limits, preset capacity, home flags, auxiliary commands and tour options match the inputs accepted for that profile

#### Scenario: Update a PTZ configuration

- **WHEN** an authorized client sets supported defaults, speed, timeout or limits using `SetConfiguration`
- **THEN** the PTZ and Media profile descriptions return the accepted values and subsequent commands apply them
- **AND** node ownership, use count and other server-assigned fields remain authoritative

### Requirement: Apply the same PTZ associations through Media and Media2

Media and Media2 SHALL expose equivalent PTZ associations through their respective profile operations and schema. Supported add and remove operations SHALL use the same profile catalog and channel compatibility rules as PTZ compatibility queries. Profiles resolving to the same node SHALL share its physical state, and independent nodes SHALL have independent state.

#### Scenario: Attach a PTZ configuration to a custom profile

- **WHEN** a client attaches a compatible configuration to a custom profile through Media or Media2
- **THEN** the profile reports the same configuration and node through both services and its token can drive the PTZ SOAP operations
- **AND** detaching PTZ through either service removes that profile's access without resetting the node for other profiles

#### Scenario: Control a node through different profiles

- **WHEN** a client moves a node using a profile obtained through Media and reads status using another profile for the same node obtained through Media2
- **THEN** both profiles report the same position and movement while a different node retains its own state

### Requirement: Execute absolute and relative movement

`AbsoluteMove` and `RelativeMove` SHALL acknowledge an accepted command before waiting for arrival. They SHALL resolve supplied or default spaces and speeds, move from the current position, and preserve the movement of omitted axis groups. Unreachable absolute targets SHALL fault. A valid relative translation SHALL move to a reachable position along the effective boundary when required.

#### Scenario: Observe travel to an absolute position

- **WHEN** a client requests a reachable pan/tilt and zoom target different from the current coordinates
- **THEN** status shows movement and intermediate positions before reporting the requested position and idle
- **AND** a later valid relative move starts from the actual position at the time of the request

#### Scenario: Reject an unreachable target

- **WHEN** a request targets a position outside the effective absolute limits
- **THEN** the operation returns the applicable fault and the existing motion plan is unaffected

### Requirement: Execute continuous movement and stop selected axes

`ContinuousMove` SHALL integrate signed velocities until superseded, stopped, limited by travel, or expired by its explicit or default timeout. A zero value SHALL stop the corresponding axis, and omitted groups SHALL retain their motion. `Stop` SHALL apply the ONVIF axis selection rules to continuous, absolute and relative movement.

#### Scenario: Stop pan and tilt while zoom remains active

- **WHEN** a client starts both groups and sends `Stop` with pan/tilt true and zoom false
- **THEN** pan and tilt retain their stopping position while zoom progresses until its own stop condition
- **AND** an unqualified `Stop` stops both groups

#### Scenario: Complete a continuous move without further requests

- **WHEN** a bounded continuous move reaches its deadline or the travel boundary for an axis
- **THEN** the affected axis ceases moving at the effective stopping position without polling
- **AND** other axes can continue until their own stopping conditions

### Requirement: Expose coherent live and saved state

`GetStatus` SHALL return the sampled position, applicable pan/tilt and zoom movement statuses, and UTC time. Internal consumers SHALL be able to read a coherent snapshot containing the same coordinates and statuses, along with current preset identity, active movement, tour identity and phase, and auxiliary activity.

#### Scenario: Restore a controller after restart

- **WHEN** an emulator with a checkpointed position and saved presets, home and tours restarts
- **THEN** position and definitions are restored for the same node identity
- **AND** motion and transient accessory activity start idle, with only configured tour auto-start eligible to initiate new work

### Requirement: Manage PTZ presets and home position

The service SHALL implement `SetPreset`, `GetPresets`, `GotoPreset`, `RemovePreset`, `SetHomePosition`, and `GotoHomePosition`. Presets SHALL store a stationary position under a stable node-scoped token and honor the advertised capacity. Recall SHALL use the movement model. Home SHALL support configurable and fixed modes with the corresponding advertised flags and write behavior.

#### Scenario: Save and recall a preset

- **WHEN** a client saves a preset at a stationary position, moves away, and recalls its token
- **THEN** a profile on the same node can observe movement back to the saved coordinates
- **AND** updating an existing preset reuses its token, and a removed token cannot be recalled

#### Scenario: Use a fixed home

- **WHEN** a client recalls the home of a fixed-home node and attempts to overwrite it
- **THEN** recall moves to the configured home position, and overwrite returns the applicable fixed-home fault

### Requirement: Manage preset tour definitions

The service SHALL implement `GetPresetTours`, `GetPresetTour`, `GetPresetTourOptions`, `CreatePresetTour`, `ModifyPresetTour`, and `RemovePresetTour`. It SHALL validate capacity, options, token scope, and spots referencing preset tokens, home, or explicit positions. It SHALL retain stable profile-scoped tour tokens and compute live status independently of the status supplied by the client.

#### Scenario: Create and edit a tour

- **WHEN** a client creates an empty tour and modifies it with supported spot, speed, stay time and starting-condition parameters
- **THEN** the tour can be read by its original token and appears in the owning profile's tour list
- **AND** a reference to a preset on a different node is rejected without changing the saved tour

### Requirement: Run and control preset tours

`OperatePresetTour` SHALL support `Start`, `Pause` and `Stop`, including resuming a paused tour with `Start` and restarting a running tour with `Start`. Execution SHALL honor spot speed, dwell, order, recurrence count and duration, and the node's single auto-start tour. Phase progression SHALL continue independently of client polling.

#### Scenario: Run a tour in backward order

- **WHEN** a tour with backward direction and both recurrence limits is started
- **THEN** it visits spots in reverse order, uses the configured dwell times, and returns to idle when the first recurrence limit is reached

#### Scenario: Pause, resume and stop

- **WHEN** a client pauses an active tour, resumes it with `Start`, and stops it
- **THEN** no tour movement or spot advancement occurs while paused
- **AND** the service reports the resumed progression and finally idle, without a stale timer advancing the stopped tour

### Requirement: Process PTZ auxiliary commands

`SendAuxiliaryCommand` SHALL accept the commands advertised by the selected node and apply their documented simulated effects. The bundled catalog SHALL include every reserved command in the applicable ONVIF Core auxiliary list, including wiper, washer, washing procedure, and IR lamp modes. Additional accessories SHALL be representable by documented emulator-defined commands.

#### Scenario: Change an accessory mode

- **WHEN** a client sends an advertised IR lamp automatic-mode command
- **THEN** the node records automatic mode and emits the associated auxiliary notification
- **AND** the live snapshot can show the command and resulting mode while preserving any concurrent movement or tour

#### Scenario: Reject an unadvertised command

- **WHEN** a client submits an unknown accessory command or unsupported argument
- **THEN** it receives a SOAP fault and the accessory state and event stream contain no change for that request

### Requirement: Publish PTZ notifications through Event

The Event service SHALL discover and deliver the ONVIF preset lifecycle and tour configuration property topics. It SHALL also publish documented emulator-namespace topics for movement transitions and accepted auxiliary actions. Notifications SHALL identify the affected PTZ source, use committed state, and support topic filtering. Synchronization SHALL provide current PTZ properties.

#### Scenario: Complete or interrupt a preset recall

- **WHEN** a client recalls a preset
- **THEN** the accepted recall emits `Invoked` followed by exactly one of `Reached` or `Aborted`
- **AND** departure from a reached preset emits `Left`

#### Scenario: Follow preset tour changes through PullPoint

- **WHEN** a filtered subscriber synchronizes and a tour is modified, paused, or removed
- **THEN** the subscriber receives the matching initialized, changed or deleted property messages with the owning profile, tour token and structured tour data
- **AND** `StateChange` indicates a transition of tour state

### Requirement: Preserve state on invalid requests

The service SHALL apply each operation's authorization, token validation and SOAP fault contract before committing a change. Rejected requests and failed durable writes SHALL leave the affected committed state intact and SHALL emit no notifications for the rejected mutation.

#### Scenario: Reject invalid or unauthorized mutation

- **WHEN** a request supplies an unknown profile, a profile without PTZ, an incompatible space, a nonfinite value, or insufficient access rights
- **THEN** the service returns the applicable operation fault and leaves the existing movement, saved data and PTZ notifications free of side effects from that request

### Requirement: Provide saved PTZ definitions on clean startup

When no PTZ checkpoint exists, the bundled configuration SHALL make five saved presets at distinct, evenly spaced pan positions available on the bundled PTZ node. It SHALL make one saved tour available on the main-stream profile. The tour SHALL reference those presets in ascending pan order and make one forward pass when started manually.

#### Scenario: Open PTZ after clean startup

- **WHEN** the server starts with the bundled configuration and no PTZ checkpoint
- **THEN** the main-stream PTZ page and ONVIF reads show the same five preset tokens and one tour with five preset references in order
- **AND** the secondary stream on the same node exposes the same presets and an empty tour list
- **AND** the tour is idle and startup leaves the head at its configured starting position

#### Scenario: Recall a preset and run the bundled tour

- **WHEN** an authorized client recalls a bundled preset and then starts the bundled tour
- **THEN** the head reaches the recalled position and visits each saved tour spot in ascending pan order
- **AND** the tour returns to idle after the last spot and keeps its saved definition

### Requirement: Respect checkpoint precedence over bundled PTZ definitions

The server SHALL use an existing PTZ checkpoint as the source for saved PTZ definitions on restart. The bundled definitions SHALL be used only when no checkpoint exists.

#### Scenario: Restart after editing and deleting bundled definitions

- **WHEN** an authorized client edits a bundled preset, deletes the bundled tour and the remaining unwanted presets, and restarts the server
- **THEN** the edited preset retains its saved token and values, and the deleted definitions stay absent

#### Scenario: Restart with a checkpoint containing empty lists

- **WHEN** the server starts with an existing PTZ checkpoint whose preset and tour lists are empty
- **THEN** those lists remain empty

#### Scenario: Start with an older configuration

- **WHEN** the server starts with a configuration that has no initial definitions and no PTZ checkpoint
- **THEN** it starts with empty preset and tour lists
