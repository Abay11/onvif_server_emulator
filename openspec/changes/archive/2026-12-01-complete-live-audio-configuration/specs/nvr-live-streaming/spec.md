# Spec Delta

## ADDED Requirements

### Requirement: Resolve forward audio from profile attachments

The emulator SHALL resolve the live forward audio input and encoding from the requested profile's compatible AudioSource and AudioEncoder attachments in its channel. A profile SHALL offer a forward audio track only when the pair is complete and effective. A source change SHALL reach every referencing profile.

#### Scenario: Stream independent profiles and channels

- **WHEN** live profiles on one or several channels have different sources or encoder settings
- **THEN** each profile URI streams the audio from its selected source using its own encoder configuration
- **AND** video-only profiles omit the forward audio section and eligible tagged sessions keep their separately negotiated backchannel section

#### Scenario: Change a source configuration

- **WHEN** a valid Set operation selects a different same-channel AudioSource for a configuration in use
- **THEN** fresh sessions for every referencing profile deliver that input
- **AND** profiles that use other source configurations retain their effective inputs

### Requirement: Advertise and transmit the configured RTP audio format

The SDP forward audio mapping SHALL identify the effective codec, G.726 packing and 8000 Hz mono clocking for the requested profile. The RTP payload type and packet bytes SHALL agree with that mapping. AAL2 codes SHALL be packed most-significant-bit first and RFC 3551 G.726 codes SHALL use the specified least-significant-bit-first packing.

#### Scenario: Verify every configured forward audio mode

- **WHEN** a client negotiates each supported forward audio mode on a live profile
- **THEN** PCMU uses RTP payload type 0 and PCMA uses type 8 at 64 kbps
- **AND** the G.726 modes at 16, 24, 32 and 40 kbps use dynamic payload types and the corresponding `G726-<kbps>/8000` or `AAL2-G726-<kbps>/8000` SDP mapping
- **AND** RTP packets decode to the selected source waveform using the advertised law or codeword packing, including codewords that span octet boundaries

### Requirement: Renew affected live audio sessions

An activated change to a profile's effective forward audio SHALL end its superseded RTSP media sessions and permit a fresh DESCRIBE, SETUP and PLAY at the same profile URI. The server SHALL keep each superseded session's negotiated format until it ends and SHALL preserve unrelated live sessions.

#### Scenario: Change the codec during streaming

- **WHEN** a profile switches encoder variants or an in-use encoder's bitrate changes while clients are playing affected and unaffected profiles
- **THEN** only sessions for profiles with changed effective audio end
- **AND** a client that reconnects to an affected profile receives the new SDP and matching RTP
- **AND** an unaffected session continues playing even when it shares the video producer or RTSP transport connection

#### Scenario: Send a no-op, a rename or a rejected update

- **WHEN** the effective audio input, encoder and negotiated stream parameters remain the same
- **THEN** the current live sessions continue using their existing negotiation
