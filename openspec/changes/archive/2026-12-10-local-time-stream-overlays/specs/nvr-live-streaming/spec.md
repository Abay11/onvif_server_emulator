# Spec Delta

## MODIFIED Requirements

### Requirement: Render committed OSDs on live video

The emulator SHALL render committed OSDs for the live profile's video source configuration on both synthetic and file-backed live video, replacing the elapsed timer. Successful OSD changes SHALL reach affected open streams without client reconnection. Date/time overlays SHALL display device wall-clock time in the emulator process's local time zone and use the selected date and time formats.

#### Scenario: Edit an overlay while viewing a stream

- **WHEN** a client is receiving live video and an authorized Media2 client creates, modifies or deletes an OSD for its source configuration
- **THEN** subsequent decoded frames show the committed result at the same RTSP session and URI
- **AND** streams using a different source configuration do not show the change

#### Scenario: Display a different stream number for each profile

- **WHEN** both bundled profiles stream from their shared source configuration and its OSD includes channel and stream fields
- **THEN** both display channel 1, the main profile displays stream 1 and the secondary profile displays stream 2
- **AND** changing a display name leaves the displayed numbers unaffected

#### Scenario: Show local wall-clock date and time

- **GIVEN** the emulator runs in a time zone where the local date differs from UTC for the test instant
- **WHEN** a client receives live video with `Date`, `Time`, or `DateAndTime` OSDs on a synthetic or file-backed profile or a manual live alias
- **THEN** the decoded video shows the applicable local date and advancing local time using the selected formats
