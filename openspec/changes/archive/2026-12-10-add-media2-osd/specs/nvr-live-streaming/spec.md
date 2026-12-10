# Live Streaming Spec Delta

## ADDED Requirements

### Requirement: Render committed OSDs on live video

The emulator SHALL render committed OSDs for the live profile's video source configuration on both synthetic and file-backed live video, replacing the elapsed timer. Successful OSD changes SHALL reach affected open streams without client reconnection. Date/time overlays SHALL display device wall-clock time in the selected format.

#### Scenario: Edit an overlay while viewing a stream

- **WHEN** a client is receiving live video and an authorized Media2 client creates, modifies or deletes an OSD for its source configuration
- **THEN** subsequent decoded frames show the committed result at the same RTSP session and URI
- **AND** streams using a different source configuration do not show the change

#### Scenario: Display a different stream number for each profile

- **WHEN** both bundled profiles stream from their shared source configuration and its OSD includes channel and stream fields
- **THEN** both display channel 1, the main profile displays stream 1 and the secondary profile displays stream 2
- **AND** changing a display name leaves the displayed numbers unaffected

### Requirement: Display live PTZ coordinates and active operation

PTZ OSDs SHALL use the live state of the node associated with the stream. Coordinates SHALL show the sampled pan, tilt and zoom position. The operation overlay SHALL show movement, active preset recall or tour progress when applicable and be hidden when idle. A stream without a PTZ association SHALL omit PTZ text.

#### Scenario: Follow movement and preset recall

- **WHEN** a client moves the node, stops it, and recalls a preset from a different position
- **THEN** the coordinates follow the same position as PTZ status, the movement indicator clears at stop, and the recall shows the target preset while travelling
- **AND** recall status clears when the operation reaches its target or is interrupted

#### Scenario: Follow a running tour during dwell

- **WHEN** the node runs a preset tour
- **THEN** the status identifies the active tour and current spot during travel and dwell
- **AND** when the tour ends or is stopped the tour status clears

## MODIFIED Requirements

### Requirement: Reuse compatible encoded video

The emulator SHALL reuse one encoded video source for concurrent default synthetic JPEG streams with equivalent video settings and compatible OSD output. Sharing SHALL preserve each profile's tracks and availability for its active clients. Streams with incompatible effective input, encoding settings or OSD output SHALL produce the independently configured video.

#### Scenario: Share video across profiles with different tracks

- **WHEN** clients open two default JPEG profiles with identical video settings, compatible OSD output and different audio or metadata tracks
- **THEN** runtime inspection shows one video encoder for both and each session receives only the tracks attached to its profile
- **AND** the remaining session continues receiving video when the other disconnects

#### Scenario: Split the encoder when settings differ

- **WHEN** two clients concurrently request profiles with different resolutions or effective encoding settings
- **THEN** each receives the configured video and shares encoding only with equivalent profiles

#### Scenario: Split shared video after enabling stream-specific OSD

- **WHEN** two active profiles share one encoded video source and the shared source configuration gains an OSD that displays each profile's stream number
- **THEN** each already-open stream shows its own number without reconnecting
- **AND** runtime inspection shows independent encoding for the different output
