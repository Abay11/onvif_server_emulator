## ADDED Requirements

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

#### Scenario: Attempt to select H.264

- **WHEN** an authorized client sends a video encoder update selecting `H264`
- **THEN** the service returns the applicable fault
- **AND** subsequent reads and stream negotiation still report JPEG
