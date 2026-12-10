# Spec Delta

## ADDED Requirements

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
