## ADDED Requirements

### Requirement: JPEG video in recording and replay

Replay SHALL serve baseline JPEG over RTP for recorded video tracks. Recording and Search operations that report a video encoding SHALL describe that track as JPEG. The JPEG stream SHALL retain the existing ONVIF replay timestamp and range behavior.

#### Scenario: Inspect and replay a recording

- **WHEN** a client reads the available video track information and requests replay for a recorded interval
- **THEN** the video track is reported as JPEG and the replay SDP and RTP payload agree with that encoding
- **AND** the playback timestamps refer to the requested UTC interval

#### Scenario: Replay an archive after configuration conversion

- **WHEN** the administrator upgrades an existing installation with simulated recorded intervals
- **THEN** Search and Replay use the previous recording, job, source, and track identities
- **AND** the same intervals and gaps are observable with JPEG video
