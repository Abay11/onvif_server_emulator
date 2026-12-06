# Spec Delta

## ADDED Requirements

### Requirement: Read recording options

The enabled Recording Control service SHALL accept SOAP 1.2 `GetRecordingOptions` at its advertised endpoint using `READ_MEDIA`. The request SHALL contain one Recording Control `RecordingToken` of type `tt:RecordingReference`. The operation SHALL resolve the token against the shared archive and return the options for that recording.

#### Scenario: Query an existing recording

- **WHEN** an authorized client sends a token returned by `GetRecordings`
- **THEN** the service returns `trc:GetRecordingOptionsResponse` containing one `trc:Options` with `trc:Job` followed by `trc:Track`
- **AND** `Job` has unqualified `Spare="0"` and `Track` has unqualified `SpareTotal`, `SpareVideo`, `SpareAudio`, and `SpareMetadata` attributes set to zero
- **AND** the `Job` attribute `CompatibleSources` lists only the bound profile token when that profile remains a valid recording source, or is an empty list when the source is unavailable

#### Scenario: Query retained recording identity

- **WHEN** a client queries an existing recording after stopping its job or clearing its footage
- **THEN** the service continues to return options for that recording token

#### Scenario: Query an unknown token

- **WHEN** a schema-valid request contains a token that identifies no recording, including a job token or an empty token
- **THEN** the service returns a SOAP 1.2 fault with `Sender / ter:InvalidArgVal / ter:NoRecording`

#### Scenario: Send invalid recording options input

- **WHEN** an authorized client sends a missing, repeated, wrongly qualified, or structurally invalid token element
- **THEN** the service returns a SOAP Sender fault

#### Scenario: Query without media read permission

- **WHEN** SOAP authentication is enabled and a caller lacks `READ_MEDIA`
- **THEN** the service denies access without returning recording options

### Requirement: Advertise Recording Control capabilities

The enabled Recording Control service SHALL return one Recording Control `Capabilities` element in the Recording Control `GetServiceCapabilitiesResponse` for an empty SOAP 1.2 request using `PRE_AUTH`. Its values SHALL describe the configured simulator's supported operations, encodings, and capacity and remain stable across job and archive changes during that run.

#### Scenario: Read capabilities on an empty or populated archive

- **WHEN** a client requests Recording Control capabilities, including before authentication
- **THEN** `Capabilities` has unqualified attributes `Options="true"`, `DynamicRecordings="false"`, and `DynamicTracks="false"`
- **AND** `Encoding` is a nonempty XML list containing `JPEG` and only audio encodings supported for recording in that server configuration
- **AND** `MaxRate` and `MaxTotalRate` are finite positive simulated limits in kbit/s, with `MaxTotalRate` at least `MaxRate`
- **AND** `MaxRecordings` is an integer-valued capacity of at least one, accounting for one slot per configured channel and any retained archive channels outside the configured topology

#### Scenario: Discover Recording Control with capabilities requested

- **WHEN** a client sends Device `GetServices` with `IncludeCapability=true` or `1`
- **THEN** the enabled Recording Control entry contains a Device `Capabilities` wrapper with one Recording Control `Capabilities` element whose attribute values match the direct response

#### Scenario: Discover services without Recording Control capability data

- **WHEN** a client requests Device `GetServices` with `IncludeCapability=false` or `0`, or Recording Control is disabled
- **THEN** the enabled Recording Control entry omits its capability wrapper, or the disabled entry is absent
