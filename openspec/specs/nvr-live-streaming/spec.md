# nvr-live-streaming Specification

## Purpose

Deliver the media configured for each NVR profile while reducing redundant video encoding on the host.

## Requirements

### Requirement: Profile-specific live streams

Media and Media2 SHALL resolve each stream profile to its own stable live URI using the requested supported transport and the configured advertised endpoint. The endpoint SHALL deliver video matching the configured encoding parameters and the audio and metadata tracks attached to the profile.

#### Scenario: Inspect two streams with different configurations

- **WHEN** a client requests stream URIs for profiles with different resolutions and only one has an audio attachment
- **THEN** the returned URIs are distinct and the resulting media matches each profile's resolution and track composition

#### Scenario: Change the video settings of an existing profile

- **WHEN** changed settings are activated for an existing profile
- **THEN** its live URI still resolves and new sessions receive the updated settings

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

### Requirement: ONVIF backchannel negotiation

An enabled live profile with compatible AudioOutput and AudioDecoder attachments SHALL offer ONVIF audio backchannel at its existing Media and Media2 stream URI. The first successful DESCRIBE with `Require: www.onvif.org/ver20/backchannel` SHALL list every supported decoder format in the backchannel audio section with ONVIF direction attributes. The emulator SHALL receive audio after successful SETUP and PLAY using the ONVIF backchannel flow.

#### Scenario: Start the runtime image with the bundled configuration

- **WHEN** a client obtains the main and secondary profile URIs from Media or Media2 on the first startup and sends a tagged DESCRIBE for each URI
- **THEN** both profiles offer backchannel without editing the configuration or restarting
- **AND** a completed session that received valid audio creates a WAV capture in `/tmp`

#### Scenario: Discover every decoder in the first SDP

- **WHEN** a client sends the first tagged DESCRIBE for an eligible profile
- **THEN** the SDP contains an additional `m=audio` section with its own control URI and `a=sendonly`
- **AND** its payload list and RTP mappings cover PCMU, PCMA, G726-16, G726-24, G726-32, and G726-40, each at an 8000 Hz RTP clock rate
- **AND** the forward media sections use `a=recvonly` in that ONVIF SDP

#### Scenario: Describe a profile without requesting talkback

- **WHEN** a client sends DESCRIBE without the backchannel tag
- **THEN** it receives the normal forward tracks for that URI

#### Scenario: Request backchannel on an ineligible live profile

- **WHEN** a client adds the backchannel tag to DESCRIBE on a profile without an active compatible pair
- **THEN** the server returns RTSP 551 with the backchannel tag in Unsupported

### Requirement: Decode the client-selected RTP format

The receiver SHALL decode each advertised G.711 and G.726 payload using the negotiated RTP payload mapping. It SHALL accept unicast RTP/RTCP over UDP, RTSP-interleaved TCP, and the enabled HTTP or HTTPS RTSP tunnels. A malformed or unsupported payload SHALL be discarded without audio output.

#### Scenario: Send audio using each advertised encoding

- **WHEN** a client performs tagged SETUP and PLAY and sends a reference waveform using any advertised encoding and supported backchannel transport
- **THEN** the destination receives the corresponding decoded audio and selected forward tracks continue streaming

### Requirement: Route audio to the channel destination

The receiver SHALL route decoded audio to the configured destination for its channel. Speaker mode SHALL use the system default playback device accessible to the emulator process. File mode SHALL produce one distinct capture per session with received audio, in the configured format.

#### Scenario: Play through the default output

- **WHEN** a client sends valid talkback audio to a channel in speaker mode
- **THEN** the audio plays through the default device and no capture file is created

#### Scenario: Record each supported file format

- **WHEN** a client sends valid audio to a channel in file mode and ends the session
- **THEN** the destination directory contains a completed MP3, mono PCM WAV, or raw signed 16-bit little-endian mono PCM capture according to the setting
- **AND** WAV and raw PCM use an 8000 Hz sample rate
- **AND** repeating the session creates a separate file without overwriting the earlier capture

#### Scenario: Destination fails

- **WHEN** an audio device or recording destination fails during a session
- **THEN** the emulator reports the affected channel and destination, releases its receive resources, and continues serving unrelated sessions

### Requirement: Isolate concurrent NVR backchannels

Talkback SHALL be independently routable across enabled NVR channels. At most one client SHALL hold the talkback session for a given channel across all of its profiles. The emulator SHALL release that session's ownership and finish its capture on TEARDOWN, disconnect, timeout, or orderly shutdown.

#### Scenario: Talk to two channels concurrently

- **WHEN** two clients send different audio simultaneously to profiles on two file-mode channels
- **THEN** their captures contain the corresponding channel's audio
- **AND** closing the first session finalizes its file while the second continues receiving audio

#### Scenario: Compete for the same channel through different profiles

- **WHEN** a second client attempts backchannel SETUP on a different profile of a channel with an active talkback session
- **THEN** it receives RTSP 453 and the first session continues
- **AND** a new client can establish talkback after the first session releases the channel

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
