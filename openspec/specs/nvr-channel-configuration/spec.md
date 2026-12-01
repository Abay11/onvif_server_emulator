# nvr-channel-configuration Specification

## Purpose

Expose a single NVR with independently configurable inputs and consistent source ownership across ONVIF services.

## Requirements

### Requirement: Persistent channel topology

The device SHALL support 1–32 channels. Each channel SHALL have a distinct video source, its own component inventory and ONVIF configuration entities, and one or more configurable video streams with distinct media profiles. Identities in the explicit topology SHALL survive restart, renaming and edits to other channels.

#### Scenario: Start with the bundled configuration

- **WHEN** the emulator starts with the bundled configuration
- **THEN** it exposes one channel defined by the explicit topology

#### Scenario: Configure heterogeneous inputs

- **WHEN** the administrator configures 32 channels, adds two streams with different resolutions to the first channel, and enables audio only on that channel
- **THEN** the running device exposes 32 distinct video sources and the configured profiles, with audio available only on the first channel

#### Scenario: Reject an invalid channel count

- **WHEN** an administrator submits zero or more than 32 channels
- **THEN** the configuration is rejected and the saved and active topologies are preserved

### Requirement: Channel-scoped ONVIF compatibility

The device SHALL use channel ownership and operation-specific compatibility rules for Media and Media2 profile queries and associations and PTZ compatibility queries. Requests without a profile selector SHALL retain the scope defined by the operation. Source and capability listings SHALL reflect the active topology.

#### Scenario: Query compatibility on a channel without audio

- **WHEN** a client queries compatible audio configurations using a valid profile from a video-only channel
- **THEN** the response contains no compatible audio configurations, even if a different channel supports audio

#### Scenario: Reject a cross-channel association

- **WHEN** a client attempts to attach a configuration owned by another channel to a valid media profile
- **THEN** the device returns the applicable SOAP fault and preserves the profile

#### Scenario: Query an unknown profile

- **WHEN** a client supplies an unknown profile token to a compatible-configuration query
- **THEN** the device returns the operation's unknown-profile fault

### Requirement: Channel administration

The admin WebUI SHALL allow administrators to select the channel count, populate new channels from a template, and edit each channel's components and stream list. Topology saves SHALL validate the entire configuration, reject stale revisions, and indicate that restart is required to activate changes.

#### Scenario: Review a saved topology before activation

- **WHEN** an administrator saves new channels and customizes one of their streams
- **THEN** the UI shows the saved configuration as pending restart while the running ONVIF device continues to expose its active topology

### Requirement: Per-channel Audio Output settings

The configuration and admin WebUI SHALL expose an Audio Output section for each channel with disabled, default speaker, and file destinations. Channel settings SHALL declare a destination mode explicitly. File mode SHALL require an absolute destination directory and one of MP3, raw PCM, and WAV. Settings SHALL activate with the channel topology at restart.

#### Scenario: Save different Audio Output destinations

- **WHEN** the administrator selects speaker mode on one channel and configures file mode with a format and directory on another
- **THEN** the WebUI persists the choices and indicates that restart is required
- **AND** the two channels use their selected destinations after restart

#### Scenario: Load an explicitly disabled channel

- **WHEN** a channel's Audio Output mode is `disabled` and its talkback catalogs and links are absent or empty
- **THEN** it exposes no talkback output or decoder for that channel

#### Scenario: Reject incomplete file settings

- **WHEN** the administrator saves file mode without a destination directory or with an unsupported format
- **THEN** validation rejects the save and preserves the prior settings

### Requirement: Channel-owned audio output inventory

Each active talkback channel SHALL expose one audio output, one output configuration, and one decoder configuration with stable tokens. Device and DeviceIO capabilities and output enumeration SHALL reflect that inventory. Media and Media2 SHALL expose the same configurations and use counts, and decoder options SHALL describe the formats the corresponding RTSP profile can receive using each service's schema.

#### Scenario: Discover two enabled channels

- **WHEN** two of three configured channels have active Audio Output and a client queries capabilities, inventories, and compatible configurations
- **THEN** the audio output count is two and the services return the corresponding stable tokens
- **AND** the disabled channel has no compatible talkback configuration

#### Scenario: Query the decoder options

- **WHEN** a client queries options for a valid decoder or eligible profile
- **THEN** Media reports G.711 at 64 kbps and G.726 at 16, 24, 32, and 40 kbps at 8 kHz in the legacy options structure
- **AND** Media2 reports PCMU, PCMA, and the four G.726 RTP encoding names with their applicable bitrates and sample rate

### Requirement: Explicit talkback catalogs and bundled defaults

Enabled channels SHALL declare their `AudioOutput` and `AudioDecoder` catalogs explicitly in `channels.config`. The bundled `media_profiles.config` SHALL contain matching catalogs and references using the same tokens. The bundled channel SHALL use file mode with WAV capture in `/tmp`, and both bundled live profiles SHALL reference the output and decoder in both files. The active topology SHALL be derived from `channels.config`.

#### Scenario: Inspect the bundled configuration

- **WHEN** a developer loads the bundled channel and media profile configurations
- **THEN** both files contain the explicit audio output and decoder entries and matching references for the main and secondary profiles
- **AND** the active channel's WAV destination is `/tmp`

### Requirement: Configure backchannel through ONVIF

Media and Media2 SHALL support the applicable audio output and decoder get, options, set, and profile attachment operations, including legacy compatible queries. They SHALL enforce channel ownership and the service-specific dependency, access, persistence, and fault rules. SDP SHALL reflect the effective attachments for new sessions.

#### Scenario: Attach a same-channel output and decoder

- **WHEN** a client attaches the compatible output and decoder configurations to an eligible profile using either service
- **THEN** both services report the same associations
- **AND** a new tagged DESCRIBE offers backchannel on the existing stream URI

#### Scenario: Remove a decoder

- **WHEN** a client removes a decoder from a profile through an allowed operation
- **THEN** the updated profile persists and a new tagged DESCRIBE on that URI receives RTSP 551

#### Scenario: Submit an invalid mutation

- **WHEN** a client attempts to attach a different channel's decoder, supplies an unknown token, or lacks the operation's access rights
- **THEN** the operation returns the applicable SOAP fault and preserves the active and saved associations

#### Scenario: Update a decoder configuration

- **WHEN** a client submits a valid decoder rename through a Set operation
- **THEN** the supported name change is observable with the persistence defined by the service
- **AND** the decoder continues to accept every advertised format

### Requirement: Read and set live audio configurations

Media and Media2 SHALL read and modify existing forward AudioSource and AudioEncoder configurations using their service-specific operations. GetProfile where defined, GetProfiles, and configuration reads SHALL show current settings for the requested tokens and profile types. The device SHALL preserve configuration identity and derive use counts from profile associations.

#### Scenario: Write through one service and read through both

- **WHEN** an authorized client updates the source name or selects a supported same-channel SourceToken, or changes the encoder name or selects a supported bitrate for its variant
- **THEN** both services report the updated configuration and every referencing profile shows the updated values in the applicable schema
- **AND** a persisted change is present after restart under the same channel, configuration and profile tokens

#### Scenario: Preserve operation contracts

- **WHEN** a client sends an unknown token, incompatible source, unsupported encoder tuple, invalid request or unauthorized mutation
- **THEN** the service returns the applicable fault and preserves the active and saved settings
- **AND** a client-supplied use count cannot change profile associations

### Requirement: Select an audio encoder variant by configuration token

Each audio-enabled channel SHALL offer separately named configurations with stable tokens for RFC 3551 G.726 and G.726 AAL2. Media and Media2 SHALL report `Encoding=G726` for both using standard fields. A profile SHALL select its wire variant by attaching a compatible encoder token. A configuration rename SHALL preserve its variant.

#### Scenario: Switch G.726 packing through either Media service

- **WHEN** a client lists compatible encoders for a profile and attaches the G.726 AAL2 token using Media AddAudioEncoderConfiguration or Media2 AddConfiguration
- **THEN** both services report the attached token, its current name, Encoding G726 and bitrate
- **AND** a fresh RTSP session advertises and transmits AAL2 packing
- **AND** other profiles keep their encoder associations

#### Scenario: Set the bitrate or rename an AAL2 configuration

- **WHEN** a client sets a supported bitrate or renames the AAL2 configuration using its token
- **THEN** its variant remains AAL2 and every profile using the token reads the updated values
- **AND** the same token and variant are available after restart

### Requirement: Discover compatible live audio settings

Media and Media2 SHALL return source and encoder options scoped by the applicable profile and configuration tokens, using their intersection when both are supplied. Compatible queries, profile associations and source options SHALL enforce channel ownership. Encoder options SHALL describe settings the device can apply to the selected configuration and stream.

#### Scenario: Query forward encoders and configure each returned format

- **WHEN** a client queries encoder options for an audio-enabled profile
- **THEN** applicable options cover PCMU and PCMA at 64 kbps and G.726 in both packings at 16, 24, 32 and 40 kbps, all at 8 kHz mono
- **AND** the compatible configuration queries expose separate tokens and default display names for the wire variants
- **AND** Options use standard encoding, bitrate and sample rate fields and list only tuples supported in the requested scope
- **AND** a tuple returned for a configuration token is accepted by Set for that token

#### Scenario: Query a video-only or different channel

- **WHEN** the selected profile has no compatible audio configurations or the request names an unrelated channel's configuration
- **THEN** the service returns the schema-valid empty result where allowed or the applicable fault
- **AND** it exposes no source or encoder owned by the other channel as compatible

### Requirement: Edit the active audio encoder in the WebUI

The NVR Channels page SHALL display the active encoder for each applicable live profile and let an authorized administrator select a compatible encoder configuration from a dropdown. The UI SHALL display the associated bitrate and allow compatible bitrate edits. Saving SHALL persist and activate the change without an application restart. The UI SHALL identify the profiles sharing a configuration affected by a bitrate edit.

#### Scenario: Switch one profile to an AAL2 encoder

- **WHEN** the administrator selects the G.726 AAL2 configuration for one of two profiles using the RFC 3551 configuration
- **THEN** only the selected profile switches its attachment and its fresh RTSP session uses AAL2 packing

#### Scenario: Apply a shared bitrate change

- **WHEN** the administrator saves 24 kbps on the AAL2 encoder referenced by two profiles
- **THEN** both profiles display the new bitrate and fresh RTSP sessions use AAL2-G726-24
- **AND** profiles using an independent encoder retain their settings

#### Scenario: Save a stale or invalid selection

- **WHEN** a concurrent change makes the editor's revision stale or the selection fails validation or persistence
- **THEN** the UI reports the failure and keeps the edit available while the active settings and live sessions retain their prior state
