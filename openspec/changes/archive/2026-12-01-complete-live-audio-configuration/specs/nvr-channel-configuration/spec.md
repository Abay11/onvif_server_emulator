# Spec Delta

## ADDED Requirements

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
