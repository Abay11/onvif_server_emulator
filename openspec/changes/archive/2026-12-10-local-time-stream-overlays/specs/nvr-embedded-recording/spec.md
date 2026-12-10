# Spec Delta

## ADDED Requirements

### Requirement: Display archive time on replay video

The emulator SHALL burn a built-in date and time overlay into archive replay video. Each decoded frame SHALL show its ONVIF RTP extension `0xABAC` NTP instant converted to the emulator process's local time zone at whole-second precision. The overlay's presence and appearance SHALL be independent of the live OSD catalog and its Media2 and WebUI controls.

#### Scenario: Play from a covered clock time

- **GIVEN** the emulator runs in a non-UTC time zone and the requested start has video coverage
- **WHEN** a client starts replay with an absolute clock range
- **THEN** the first decoded frame displays the local date and time corresponding to the selected synchronization point for the request
- **AND** later frames display the local date and time of their own `0xABAC` timestamps in both supported rate-control modes

#### Scenario: Seek to a different archive point during playback

- **WHEN** a client performs a valid immediate seek on the current session, including to a gap with footage later in the range
- **THEN** the first decoded frame of the replacement PLAY displays the local date and time of the selected archive point carried in its `0xABAC` timestamp
- **AND** when the requested start falls in a gap, that frame displays the time of the next eligible fragment

#### Scenario: Reject a seek with no footage

- **WHEN** a client sends an immediate PLAY with no footage in the requested range
- **THEN** the existing replay frames continue to display dates and times matching their own `0xABAC` timestamps

#### Scenario: Replay independently of live OSD changes

- **WHEN** an administrator edits or deletes all of a channel's live OSDs through Media2 or WebUI
- **THEN** both new and open replay sessions continue to display their archive date and time with the built-in appearance
