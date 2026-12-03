## ADDED Requirements

### Requirement: JPEG over RTP for live video

The emulator SHALL deliver baseline JPEG over RTP for all live video, including the manual stream aliases. SDP and RTP payload mappings SHALL describe the delivered JPEG track consistently for every supported transport. Local builds SHALL expose a single video mode.

#### Scenario: Negotiate and decode a live JPEG stream

- **WHEN** a client describes and plays a video profile or a manual stream alias
- **THEN** its SDP identifies JPEG at a 90 kHz RTP clock and packets decode as baseline JPEG using the negotiated payload type
- **AND** the audio and metadata tracks follow the existing rules for that URI

#### Scenario: Stream local JPEG input

- **WHEN** file streaming is configured with a readable JPEG still or numbered JPEG sequence
- **THEN** the live video shows that input as a JPEG RTP stream
- **AND** profile streams apply their configured resolution and frame rate

#### Scenario: Reject unsupported file input

- **WHEN** an administrator configures a video input in an unsupported format
- **THEN** validation or activation reports the unsupported input and the emulator does not attempt another video decoder

## MODIFIED Requirements

### Requirement: Reuse compatible encoded video

The emulator SHALL reuse one encoded video source for concurrent default synthetic JPEG streams with equivalent video settings. Sharing SHALL preserve each profile's tracks and availability for its active clients. Streams with incompatible effective input or encoding settings SHALL produce the independently configured video.

#### Scenario: Share video across profiles with different tracks

- **WHEN** clients open two default JPEG profiles with identical video settings and different audio or metadata tracks
- **THEN** runtime inspection shows one video encoder for both and each session receives only the tracks attached to its profile
- **AND** the remaining session continues receiving video when the other disconnects

#### Scenario: Split the encoder when settings differ

- **WHEN** two clients concurrently request profiles with different resolutions or effective encoding settings
- **THEN** each receives the configured video and shares encoding only with equivalent profiles
