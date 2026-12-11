# Spec Delta

## ADDED Requirements

### Requirement: Select device I/O status in a live overlay

The live OSD editor SHALL let administrators choose and order Digital Input and Relay status fields by port token on a Plain overlay. The picker SHALL use the running device inventory for every video source configuration. The editor SHALL retain a saved selection whose port is unavailable and let the administrator remove or replace it.

#### Scenario: Select device ports for another channel

- **WHEN** an administrator edits a Plain OSD for any active video source configuration and selects a Digital Input and a Relay
- **THEN** the same device tokens are available on every channel, including streams without PTZ
- **AND** the selected tokens and their order are restored when the overlay is reopened

#### Scenario: Edit an overlay with a retired port

- **WHEN** a saved overlay refers to a port removed after an inventory change
- **THEN** the editor marks the selection unavailable and allows the administrator to remove it or replace it with a running port


### Requirement: Select live video input per channel

The NVR Channels editor and saved topology SHALL support selecting a synthetic
video input or a readable JPEG still or sequence per channel. A channel with no
explicit selection SHALL inherit the global video input. Selections SHALL take
effect on restart.

#### Scenario: Save distinct video inputs

- **WHEN** an administrator saves a synthetic input on one channel and a JPEG
  file input on another
- **THEN** the saved topology retains both selections
- **AND** after restart each channel's live profiles use its selected input

#### Scenario: Reject an unavailable file

- **WHEN** an administrator saves a channel with an unavailable or unsupported JPEG input
- **THEN** the configuration write fails and the last saved topology remains available
