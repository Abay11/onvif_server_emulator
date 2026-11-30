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

The emulator SHALL reuse one encoded video source for concurrent default synthetic H.264 streams with equivalent video settings. Sharing SHALL preserve each profile's tracks and availability for its active clients. Streams with incompatible effective input or encoding settings SHALL produce the independently configured video.

#### Scenario: Share video across profiles with different tracks

- **WHEN** clients open two default H.264 profiles with identical video settings and different audio or metadata tracks
- **THEN** runtime inspection shows one video encoder for both and each session receives only the tracks attached to its profile
- **AND** the remaining session continues receiving video when the other disconnects

#### Scenario: Split the encoder when settings differ

- **WHEN** two clients concurrently request profiles with different resolutions or effective encoding settings
- **THEN** each receives the configured video and shares encoding only with equivalent profiles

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
