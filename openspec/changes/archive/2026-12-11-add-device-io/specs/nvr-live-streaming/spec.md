# Spec Delta

## ADDED Requirements

### Requirement: Render current device I/O states on live video

The live renderer SHALL display selected input states as Active or Inactive and relay contacts as Open or Closed, with port identification. Subsequent frames SHALL follow the running device state without an OSD save or RTSP reconnection. A removed port referenced by a saved overlay SHALL display as unavailable.

#### Scenario: Display a wired relay transition on open streams

- **GIVEN** one device has a synthetic channel and a file-backed channel
- **AND** both profiles have overlays referencing the same device input and relay

- **WHEN** a SOAP command closes the relay, activating the wired input, and later opens it
- **THEN** both open streams show the corresponding port states in their subsequent frames at each transition
- **AND** a live source without those selections does not display the device I/O fields

#### Scenario: Render an overlay referencing a removed port

- **WHEN** the server starts with a saved OSD selection for a removed token
- **THEN** the overlay displays that token as unavailable
