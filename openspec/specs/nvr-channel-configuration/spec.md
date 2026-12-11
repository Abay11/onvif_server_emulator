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

- **WHEN** a client queries encoder options using only the token of a profile on an audio-enabled channel with no audio encoder attached
- **THEN** the compatible options cover PCMU and PCMA at 64 kbps and G.726 in both packings at 16, 24, 32 and 40 kbps, all at 8 kHz mono, using the service's encoding representation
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

### Requirement: Shared persistent media profile lifecycle

Media and Media2 SHALL operate on one persistent profile inventory with unique profile tokens and one enforced profile capacity. Authorized clients SHALL be able to create and delete non-fixed profiles through either service using its own request and response schema. Successful creation and deletion SHALL be visible immediately through both services and remain effective after restart.

#### Scenario: Create an empty Media profile

- **WHEN** an authorized client sends Media `CreateProfile` with a valid name and either a unique client token or no token
- **THEN** the response contains a `trt:Profile` of type `tt:Profile` with that name, `fixed="false"`, the requested or server-generated token, and no attached configurations
- **AND** Media `GetProfile` and Media2 `GetProfiles` can retrieve the same profile by that token before and after restart

#### Scenario: Create through Media2 and delete through Media

- **WHEN** an authorized client creates a profile through Media2 with valid optional configuration references
- **THEN** Media2 returns the assigned token and Media reads the same profile and its applicable attachments
- **AND** Media `DeleteProfile` accepts that token and the profile is absent from both services after deletion and restart

#### Scenario: Delete through Media2 using a Media token

- **WHEN** an authorized client deletes a non-fixed profile through Media2 using the token assigned through Media
- **THEN** neither service lists the profile and profile-specific operations return their unknown-profile fault
- **AND** the audio configurations formerly attached to the profile remain in the shared catalog

#### Scenario: Reject an invalid lifecycle operation

- **WHEN** a client attempts Media creation with a duplicate token, creation through either service at the advertised capacity, or deletion of an unknown or fixed profile
- **THEN** the service returns the applicable fault, including `ProfileExists` for the duplicate Media token, `MaxNVTProfiles` at capacity, `NoProfile` for the unknown profile, and `DeletionOfFixedProfile` for the fixed profile
- **AND** both services show the same prior inventory and saved associations

#### Scenario: Open a profile slot

- **WHEN** an authorized client deletes a non-fixed profile at capacity through either service
- **THEN** a client can use the freed slot through the other service
- **AND** the advertised maximum is the same through both services and is at least the number of profiles loaded at startup

### Requirement: Shared audio associations and use counts

Media and Media2 SHALL expose the same persisted audio configuration identities, values and profile associations where represented by their respective schemas. Audio use counts SHALL equal the number of profiles referencing each configuration. Successful writes through either service SHALL update the shared state before success is returned. Rejected writes SHALL preserve the previous active and saved state.

#### Scenario: Associate audio with a new profile across services

- **WHEN** an authorized client creates an empty profile through Media and attaches a compatible audio configuration through Media2, or creates through Media2 and attaches through Media
- **THEN** the first attachment assigns its channel and both services report the same association and updated use count
- **AND** compatible queries exclude configurations owned by other channels after assignment
- **AND** an incompatible or unauthorized mutation returns the applicable SOAP fault without changing the saved or active profile

#### Scenario: Repeat and replace a forward audio attachment

- **WHEN** an authorized client adds the same compatible audio source or encoder configuration to a profile twice through either service and then replaces it through the other with a different compatible configuration of the same type
- **THEN** the second identical add leaves the use count unchanged
- **AND** the replacement decrements the former configuration's use count by one and increments the new configuration's use count by one in both services

#### Scenario: Remove associations without deleting configurations

- **WHEN** an authorized client removes an audio association or deletes a non-fixed profile that references audio configurations
- **THEN** both services report one fewer reference to each affected configuration while the configurations remain available
- **AND** after restart, any surviving profile retains its token, remaining associations and previously assigned channel

#### Scenario: Read back a cross-service setting change

- **WHEN** an authorized client changes a supported audio source, encoder, output or decoder setting through either service
- **THEN** both services report equivalent updated settings using their own field and encoding representations
- **AND** all referring profiles reflect the new values without a change to their association tokens or use counts
- **AND** a persisted update remains effective after restart

### Requirement: Audio encoder options reflect the selected configuration

Media and Media2 SHALL return audio encoder options that reflect the request's selectors and use each service's encoding representation.

#### Scenario: Query options for a profile with an attached audio encoder

- **WHEN** a client requests audio encoder options with only `ProfileToken` and the profile has an audio encoder attached
- **THEN** the service returns only settings that can be applied to the attached encoder through `SetAudioEncoderConfiguration`
- **AND** compatible configuration queries continue to expose alternative encoder tokens for attachment

#### Scenario: Query options before attaching an audio encoder

- **WHEN** a client requests audio encoder options with only `ProfileToken` and the profile has no audio encoder attached
- **THEN** the service returns the options of the available encoder configurations compatible with the profile

#### Scenario: Query a configuration or device-wide options

- **WHEN** a client requests audio encoder options with `ConfigurationToken`
- **THEN** the service returns options for the selected configuration, subject to compatibility with any supplied `ProfileToken`
- **AND** a request with neither selector returns device-wide options

### Requirement: Persistent JPEG encoder settings

Bundled and saved video profiles SHALL use JPEG encoder settings. Both catalogs SHALL describe the same effective JPEG resolution, frame rate, and quality for each encoder token. The administration interface SHALL validate edits against the supported RTP/JPEG settings before saving.

#### Scenario: Convert an existing configuration before activation

- **WHEN** an administrator follows the documented upgrade procedure for an earlier configuration
- **THEN** the converted configuration retains channel, profile, and encoder tokens and their associations
- **AND** compatible resolution, frame rate, and quality settings remain usable and obsolete codec-specific settings are removed

#### Scenario: Reject incompatible configuration edits

- **WHEN** an administrator saves a configuration with an unsupported codec, resolution, frame rate, or quality
- **THEN** the application reports the invalid setting and preserves the saved and active configurations

### Requirement: ONVIF JPEG encoder descriptions and options

Media and Media2 SHALL describe JPEG in their respective schemas in profile responses, video encoder configuration reads, and applicable compatible configuration and option queries. Options SHALL reflect supported settings for the applicable configuration or profile selectors.

#### Scenario: Discover JPEG for an existing profile

- **WHEN** a client reads a profile's video encoder and queries encoder options in each service
- **THEN** the configuration reports `JPEG` and the options describe JPEG using the structure required by that service
- **AND** the response omits fields specific to unavailable codecs and matches the effective video at the profile URI

#### Scenario: Query an unknown or incompatible configuration

- **WHEN** an encoder query supplies an unknown token or an incompatible selector combination
- **THEN** the service returns the applicable fault behind the existing access rules

### Requirement: Reject unavailable ONVIF encoder settings

An ONVIF video encoder write SHALL be accepted only when the operation and requested settings are supported and the caller is authorized. A request to select an unavailable encoding or encoder setting SHALL return the applicable SOAP fault without changing saved or active configuration.

#### Scenario: Request an unsupported video encoding

- **WHEN** an authorized client sends a video encoder update selecting an encoding other than `JPEG`
- **THEN** the service returns the applicable fault
- **AND** subsequent reads and stream negotiation still report JPEG

### Requirement: Manage live OSDs from NVR Channels

The NVR Channels page SHALL let an administrator select an active channel and video source configuration, see which live profiles use it, and list, create, edit, and delete its overlays, including bundled defaults. An update SHALL retain the assigned OSD token and source association.

#### Scenario: Edit a configuration shared by two streams

- **WHEN** an administrator selects a source configuration shared by the main and secondary profiles and edits a bundled overlay
- **THEN** the panel identifies both profiles and the saved overlay retains its token and source configuration
- **AND** profiles that use a different source configuration retain their own overlays

#### Scenario: Select a source from the active topology

- **WHEN** the administrator opens Live video OSD after saving topology changes that require restart
- **THEN** the panel offers the running device's video source configurations under their active channels
- **AND** changes in a topology draft saved for restart are excluded until activation

#### Scenario: Select an unused source configuration

- **WHEN** a valid source configuration has no live profile attached
- **THEN** the administrator can still manage its overlays and the panel shows that no active live profile uses it

#### Scenario: Leave an unsaved overlay draft

- **WHEN** an administrator changes an overlay and attempts to navigate away, reload, or switch the selection in a way that would discard the draft
- **THEN** the WebUI asks for confirmation and keeps the draft intact if the administrator cancels

### Requirement: Offer the implemented Media2 OSD options

The editor SHALL expose the settings and capacity supported by Media2 for the selected source configuration and display the values of existing overlays. Controls SHALL follow the selected type and placement. OSD creation and updates SHALL enforce the same supported values and capacity as Media2.

#### Scenario: Configure plain text and placement

- **WHEN** an administrator creates or edits a Plain OSD
- **THEN** the editor supports literal text, font family and size, foreground and background RGB values with independent transparency, all supported corner positions, and Custom X/Y coordinates
- **AND** the administrator can select, reorder, and clear the available Channel, Stream, PTZ coordinates, and PTZ operation fields

#### Scenario: Configure the clock

- **WHEN** an administrator edits a Date, Time, or DateAndTime OSD
- **THEN** the editor offers the applicable date and time formats, shared text styling, and placement controls
- **AND** the clock uses the same UTC time and format as an equivalent OSD created through Media2

#### Scenario: Configure a local image

- **WHEN** the source options include installed PNG assets
- **THEN** the administrator can create or edit an Image OSD by choosing one of those assets and setting its placement
- **AND** the selected asset is returned by Media2 as the corresponding device URI

#### Scenario: Load an empty asset catalog

- **WHEN** no PNG assets are available for the source
- **THEN** the editor offers the supported text types and shows that Image is unavailable

#### Scenario: Reach a capacity limit

- **WHEN** a creation or type change would exceed the total or the applicable type limit
- **THEN** the panel shows the limit and the rejected operation leaves all committed overlays intact
- **AND** editing or deleting existing overlays remains available at capacity

### Requirement: Share persisted live OSD state with Media2

The WebUI and Media2 SHALL read and write the same OSD catalog. A successful WebUI edit SHALL persist before acknowledgement, take effect in current RTSP sessions that use the selected source configuration without restarting the emulator, and survive restart.

#### Scenario: Read and update through either interface

- **WHEN** an authorized Media2 client creates or updates an overlay
- **THEN** reloading the WebUI panel shows that overlay with its current settings and token
- **AND** after the administrator edits or deletes it, Media2 queries reflect the committed result

#### Scenario: Render and persist an OSD change

- **WHEN** the administrator saves an overlay on a source configuration used by an open live stream
- **THEN** subsequent frames in that session reflect the change and the saved configuration is available after restart
- **AND** deleting the last overlay leaves the configuration empty after restart

### Requirement: Protect live OSD administration writes

OSD administration reads and writes SHALL require an enabled administrator's WebUI session. Writes SHALL require a same-origin JSON request. The server SHALL reject stale revisions, unsupported values, invalid source or overlay selections, and failed saves while preserving the last committed settings. The editor SHALL retain a failed draft and identify the reason.

#### Scenario: Save after a concurrent Media2 edit

- **WHEN** a Media2 client edits the selected source's overlays after the administrator loaded them and the administrator submits the older revision
- **THEN** the WebUI reports a conflict and keeps the draft available for review
- **AND** the newer Media2 state remains committed and visible on reload

#### Scenario: Reject an invalid request or failed persistence

- **WHEN** a request references an unknown or mismatched source, uses unsupported values, or cannot be persisted
- **THEN** the administration API reports the applicable reason and Media2 and live rendering continue using the last committed overlays

#### Scenario: Reject an unauthenticated or cross-origin write

- **WHEN** a caller without an enabled administrator's session accesses the administration API or an authenticated caller submits a cross-origin mutation
- **THEN** the request is rejected without changing the catalog, regardless of the SOAP authentication mode

### Requirement: Select device I/O status in a live overlay

The live OSD editor SHALL let administrators choose and order Digital Input and Relay status fields by port token on a Plain overlay. The picker SHALL use the running device inventory for every video source configuration. The editor SHALL retain a saved selection whose port is unavailable and let the administrator remove or replace it.

#### Scenario: Select device ports for another channel

- **WHEN** an administrator edits a Plain OSD for any active video source configuration and selects a Digital Input and a Relay
- **THEN** the same device tokens are available on every channel, including streams without PTZ
- **AND** the selected tokens and their order are restored when the overlay is reopened

#### Scenario: Edit an overlay with a retired port

- **WHEN** a saved overlay refers to a port removed after an inventory change
- **THEN** the editor marks the selection unavailable and allows the administrator to remove it or replace it with a running port

### Requirement: Select live video input per channel

The NVR Channels editor and saved topology SHALL support selecting a synthetic
video input or a readable JPEG still or sequence per channel. A channel with no
explicit selection SHALL inherit the global video input. Selections SHALL take
effect on restart.

#### Scenario: Save distinct video inputs

- **WHEN** an administrator saves a synthetic input on one channel and a JPEG
  file input on another
- **THEN** the saved topology retains both selections
- **AND** after restart each channel's live profiles use its selected input

#### Scenario: Reject an unavailable file

- **WHEN** an administrator saves a channel with an unavailable or unsupported JPEG input
- **THEN** the configuration write fails and the last saved topology remains available
