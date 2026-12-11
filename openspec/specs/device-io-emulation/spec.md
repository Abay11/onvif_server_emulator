# device-io-emulation Specification

## Purpose

Emulate the alarm inputs and relay contacts of an IPC or NVR and let administrators and ONVIF clients test their behavior and observe their states.

## Requirements

### Requirement: Device-wide I/O inventory

The emulator SHALL maintain one inventory of Digital Inputs and Relay Outputs per device. The administrator SHALL be able to save each count independently, including zero. Inventory changes SHALL take effect on restart. Retained ports SHALL keep stable tokens across restarts and count changes.

#### Scenario: Configure an NVR independently of its channels

- **WHEN** an administrator saves three inputs and two relays on a device with multiple channels
- **THEN** the WebUI shows the running inventory and the pending restart values
- **AND** after restart the whole device exposes three inputs and two relays, irrespective of how many channels or profiles it has

#### Scenario: Start with the bundled configuration

- **WHEN** the emulator starts with the bundled configuration and no saved I/O state
- **THEN** the running inventory contains two Digital Inputs and two initially inactive, normally open bistable Relay Outputs
- **AND** the WebUI and DeviceIO expose the same two Digital Input tokens
- **AND** the WebUI and both ONVIF endpoints expose the same two relay tokens

#### Scenario: Upgrade a configuration without relay definitions

- **WHEN** a device starts with legacy DigitalInputs entries, no relay definitions and no saved I/O configuration
- **THEN** it exposes those input tokens and initial states, preserves their automatic simulation settings, and starts with zero relays

#### Scenario: Restart with a saved zero count

- **WHEN** the emulator starts with bundled defaults and a saved I/O configuration with zero Relay Outputs
- **THEN** the running inventory has zero relays

#### Scenario: Reduce the port count

- **WHEN** the administrator saves a reduction in count and restarts the emulator
- **THEN** the running inventory excludes removed tokens and links to them
- **AND** a later increase does not reassign an old removed token to a new port

### Requirement: Operate device I/O from the WebUI

The Input / Output page SHALL list the running ports and their current state, show an LED and state label for each input, and show each relay contact as open or closed with its logical state. The page SHALL provide moved Digital Input automatic simulation controls and per-input Run once. Section reads SHALL require an enabled administrator's session, and mutations SHALL also require same-origin JSON.

#### Scenario: Observe actuation initiated through ONVIF

- **WHEN** a SOAP client changes a relay while the page is open
- **THEN** the contact graphic and state labels follow the device state without reloading the page
- **AND** the Detectors page no longer displays the device I/O controls

#### Scenario: Reject an invalid or conflicting save

- **WHEN** a request submits invalid counts, invalid wiring, invalid relay settings, a stale configuration revision or a write that cannot be persisted
- **THEN** the last committed settings remain in force and the WebUI retains the draft and reports the reason

### Requirement: Configure and actuate Relay Outputs from the WebUI

The page SHALL let administrators configure each running relay's mode, idle state and monostable delay. It SHALL provide explicit Activate and Deactivate commands that operate on the selected relay immediately. Relay settings SHALL use the same revisioned persistence as virtual wiring. Runtime commands SHALL leave the saved configuration and its revision intact.

#### Scenario: Switch a bistable relay from the WebUI

- **GIVEN** a normally open bistable relay is linked to an inactive Digital Input
- **WHEN** the administrator activates the relay
- **THEN** the relay and linked input remain active until the administrator or a SOAP client deactivates the relay
- **AND** the contact graphic and input LED reflect both transitions without reloading the page

#### Scenario: Activate a monostable relay from the WebUI

- **GIVEN** a monostable relay has a configured delay and idle state
- **WHEN** the administrator activates the relay
- **THEN** the controller returns the relay to its inactive logical state and configured idle contact when the delay expires
- **AND** another activation before expiry starts a new delay and explicit deactivation cancels the timer

#### Scenario: Read back relay settings across interfaces

- **WHEN** an administrator saves a relay's mode, idle state and delay through the WebUI
- **THEN** both SOAP relay inventories return the settings for the same token
- **AND** the settings are restored after restart and the logical state starts inactive

### Requirement: Simulate an input pulse

Run once SHALL apply a timed signal to the selected inactive input and release that signal automatically. It SHALL be available independently of automatic simulation settings. Release SHALL recompute the input from any signal still present.

#### Scenario: Pulse one idle input

- **WHEN** an administrator uses Run once on an inactive input
- **THEN** the selected LED lights and later clears if no other signal remains
- **AND** matching subscribers receive the effective state changes for that token

#### Scenario: Coordinate overlapping sources

- **WHEN** a linked relay closes while a Run once pulse is active and stays closed through its expiry
- **THEN** the input remains active until the last signal clears
- **AND** pulse expiry emits no false inactive transition

#### Scenario: Select an already active input

- **WHEN** the input is already active
- **THEN** the UI indicates that a new activation cannot start and the device emits no fabricated state change

### Requirement: Virtual relay contacts drive selected inputs

The administrator SHALL be able to save zero or more input links for each relay. A wired input SHALL be active while at least one linked physical contact is closed or a manual pulse is in progress. Automatic input simulation SHALL apply only while the input is unwired. Committed link changes SHALL recompute state immediately.

#### Scenario: Drive multiple inputs from one relay

- **GIVEN** one normally open relay is linked to two of three inputs
- **WHEN** a SOAP command closes and then opens the relay
- **THEN** both linked inputs activate and release with the contact
- **AND** the unlinked input shows no change caused by the command

#### Scenario: Release one of multiple closed contacts

- **WHEN** one linked relay opens with another contact to the same input still closed
- **THEN** that input stays active with no duplicate notification

#### Scenario: Wire an already closed contact

- **WHEN** the administrator saves a link from an already closed relay to an inactive input
- **THEN** the input becomes active and publishes a state change without another relay command

### Requirement: Discover and operate device I/O through ONVIF

DeviceIO SHALL expose Digital Input and Relay inventories, relay options, settings and actuation. Device Management SHALL expose the applicable compatibility relay operations against the same tokens, settings and state. Applicable capability fields SHALL reflect the running inventory. Digital Input idle-state configuration SHALL be advertised as unsupported.

#### Scenario: Enumerate the same device from both endpoints

- **WHEN** an authorized client reads DeviceIO capabilities directly and through Device GetServices with capabilities, reads Device GetCapabilities, and enumerates available ports
- **THEN** all applicable counts match the running inventory and both relay lists return the same tokens and settings
- **AND** a zero count has an empty list rather than placeholder ports

#### Scenario: Configure and actuate a relay across endpoints

- **WHEN** an authorized client sets a relay's normally closed idle state using one service and actuates the token using the other
- **THEN** the idle state and relay mode determine the physical contact, which drives the WebUI and wired inputs
- **AND** a monostable relay returns to its configured idle state after its advertised delay, while a bistable relay retains the commanded state

#### Scenario: Reject a relay command

- **WHEN** a SOAP request supplies an unknown relay token, invalid relay settings or insufficient permissions
- **THEN** it receives the applicable SOAP fault without changing state, settings, or notifications

### Requirement: Publish current I/O properties and transitions

The Event service SHALL describe supported I/O property topics with standard tokens and data types and supply current state at subscription initialization and synchronization. Each effective input and relay logical change SHALL publish a property change. Media and Media2 event metadata SHALL carry those properties for matching configured profiles.

#### Scenario: Deliver WebUI actuation and timer expiry to ONVIF subscribers

- **GIVEN** clients have matching PullPoint subscriptions or Media or Media2 metadata filters
- **WHEN** a WebUI command changes a relay's logical state or a monostable timer returns it to inactive
- **THEN** each matching subscriber receives one Changed notification for the effective transition on `tns1:Device/Trigger/Relay`, with the relay's `RelayToken` and `tt:RelayLogicalState` value
- **AND** subscribers matching the Digital Input topic receive the resulting effective input changes
- **AND** a repeated command that leaves the logical state unchanged produces no duplicate relay notification

#### Scenario: Subscribe before relay actuation

- **WHEN** two matching PullPoint subscribers initialize and a relay contact subsequently drives linked inputs
- **THEN** each subscriber receives current properties at initialization and subsequent changed properties for the relay and each changed input
- **AND** InputToken with boolean LogicalState and RelayToken with RelayLogicalState match the Event topic descriptions and device inventory

#### Scenario: Filter event metadata on different channels

- **WHEN** two profiles on different channels select I/O event topics through Media or Media2 metadata configuration
- **THEN** both metadata tracks receive matching properties from the same device inventory
- **AND** profiles whose filters exclude those topics receive no I/O notifications

#### Scenario: Synchronize after a state change

- **WHEN** a client requests a synchronization point after a relay or input changes
- **THEN** it receives current properties for the matching tokens without replaying the actuation
