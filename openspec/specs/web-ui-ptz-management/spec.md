# web-ui-ptz-management Specification

## Purpose

Let WebUI administrators manage PTZ presets and tours and observe simulated PTZ and accessory activity for a selected NVR channel.

## Requirements

### Requirement: Select an active channel and PTZ profile

The PTZ page SHALL list active channels and their compatible PTZ profiles, showing an unavailable state when a channel has no usable PTZ profile. Position, presets, and accessories SHALL be scoped to the node. Editable tours SHALL be scoped to the selected profile, while live status SHALL identify the owner of any active tour on the node.

#### Scenario: Switch between channels and profiles

- **WHEN** an administrator switches between profiles on the same node and then selects a different channel
- **THEN** same-node profiles show the same presets and hardware state with their own tour lists
- **AND** the other channel displays only its own PTZ data and actions

#### Scenario: A profile loses its PTZ configuration

- **WHEN** a selected profile is detached or deleted through ONVIF
- **THEN** subsequent reads and commands SHALL reflect the updated availability
- **AND** a pending action SHALL never be applied to a different profile or channel by fallback

### Requirement: Manage node presets

The PTZ page SHALL allow administrators to list presets, capture the stationary node position as a new preset, update an existing preset from that position while retaining its token, recall presets, and remove them subject to controller rules.

#### Scenario: Capture and recall through the shared controller

- **WHEN** an administrator captures a preset, an ONVIF client moves the node, and the administrator recalls the preset
- **THEN** the WebUI and ONVIF clients observe travel back to the saved coordinates
- **AND** the preset remains available after an application restart

#### Scenario: Reject an invalid preset change

- **WHEN** an administrator attempts to capture a moving position or remove a preset referenced by a saved tour
- **THEN** the page shows the rejection and retains the previously saved presets and tours

### Requirement: Edit profile-owned preset tours

The PTZ page SHALL allow administrators to create, edit, and remove tours. The editor SHALL support an ordered list of spots with a same-node preset, available home, or explicit position as each target, optional speeds and dwell, direction, recurrence count and duration, and auto-start. Saving SHALL validate against the active profile and controller constraints.

#### Scenario: Fill and save a tour

- **WHEN** an administrator adds or reorders spots in a tour draft
- **THEN** the page shows unsaved tour edits only in that editor
- **AND** a successful save publishes the complete tour to ONVIF and persists it for restart

#### Scenario: Reject a stale or invalid tour save

- **WHEN** the committed tour differs from the definition loaded into the editor or a new tour contains an invalid target
- **THEN** the page preserves the draft and explains the error
- **AND** the operation preserves the committed definitions and creates no partial tour

#### Scenario: Keep a draft when cancelling a selection change

- **WHEN** an administrator with unsaved edits selects another channel or profile and cancels the discard prompt
- **THEN** the current selection and draft remain intact

### Requirement: Operate saved tours

The PTZ page SHALL offer Start, Pause, Resume, and Stop for saved tours owned by the selected profile, subject to the controller's existing execution rules. The page SHALL show command acknowledgement separately from the live execution phase.

#### Scenario: Observe travel, dwell, and pause

- **WHEN** the administrator starts a saved tour, pauses during execution, and resumes it
- **THEN** live status identifies the tour, current spot, and travel, dwell, or pause phase as applicable
- **AND** stopping or reaching a recurrence limit returns it to idle

#### Scenario: Observe a tour started through ONVIF

- **WHEN** an ONVIF client starts a tour on the selected node through another compatible profile
- **THEN** live status identifies that tour and its owning profile while the editor remains scoped to the selected profile

### Requirement: Observe live movement and preset recall

The PTZ page SHALL show sampled pan, tilt, zoom, sample time, and pan/tilt and zoom movement. It SHALL distinguish active preset recall from other motion and report the latest recall's reached or aborted outcome. Refresh failures SHALL mark the last sample stale or unavailable.

#### Scenario: Observe a recall completed between refreshes

- **WHEN** the latest preset recall reaches its target or is interrupted between two status refreshes
- **THEN** the next refresh reports the preset and the actual reached or aborted outcome

#### Scenario: Observe external movement

- **WHEN** an ONVIF client moves the selected node while the PTZ page is open
- **THEN** the coordinates and movement status update without replacing an unsaved draft

### Requirement: Invoke and observe auxiliary operations

The PTZ page SHALL expose the exact commands advertised for the selected node. It SHALL show request acceptance or rejection, the most recently accepted auxiliary command, and current simulated accessory modes independently of movement and tours.

#### Scenario: Follow a washing procedure

- **WHEN** an administrator starts an advertised washing procedure
- **THEN** the page acknowledges the request and shows the washer and wiper modes progressing to off
- **AND** the last accepted command remains visible after the procedure completes

#### Scenario: Reject an unadvertised command

- **WHEN** an administrator submits a command absent from the selected node's advertised catalog
- **THEN** the request is rejected and existing accessory activity is preserved

### Requirement: Protect PTZ administration and report write failures

PTZ administration SHALL require an enabled administrator's browser session. Mutations SHALL require the same-origin administration request policy. Invalid, stale, unauthorized, and failed durable writes SHALL leave committed PTZ definitions intact and SHALL return an actionable error to the page.

#### Scenario: A save fails

- **WHEN** the state store cannot save a valid change
- **THEN** the page reports that the save failed and retains the draft
- **AND** subsequent reads show the previous committed definition
