# NVR channel configuration delta

## ADDED Requirements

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
