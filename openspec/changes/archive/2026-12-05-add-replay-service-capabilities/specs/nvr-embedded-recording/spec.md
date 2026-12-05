# Spec Delta

## ADDED Requirements

### Requirement: Query Replay Control capabilities

The enabled Replay Control service SHALL accept empty SOAP 1.2 `GetServiceCapabilities` requests in the `http://www.onvif.org/ver10/replay/wsdl` namespace at its advertised endpoint using the `PRE_AUTH` access class. The response SHALL contain exactly one Replay `Capabilities` element inside the Replay `GetServiceCapabilitiesResponse`.

#### Scenario: Query capabilities with the Replay default namespace

- **WHEN** a client sends an empty `GetServiceCapabilities` with the Replay namespace declared as its default namespace
- **THEN** the service returns HTTP 200 and a SOAP 1.2 response with unqualified boolean attributes `ReversePlayback="false"` and `RTP_RTSP_TCP="true"` on the Replay `Capabilities` element
- **AND** the response omits `SessionTimeoutRange` so clients use the RTSP default and omits `RTSPWebSocketUri`

#### Scenario: Query capabilities before authentication

- **WHEN** authentication is enabled and a client sends a valid prefixed Replay request without credentials
- **THEN** Replay returns the same capability values without an authentication challenge, even when the archive has no footage

#### Scenario: Send the operation in a different namespace

- **WHEN** a client sends an operation named `GetServiceCapabilities` in a different service namespace to the Replay endpoint
- **THEN** Replay returns a SOAP Sender fault with the `ter:TagMismatch` subcode

#### Scenario: Send an argument to the empty operation

- **WHEN** a client includes a child element inside Replay `GetServiceCapabilities`
- **THEN** Replay returns a SOAP Sender fault with the `ter:InvalidArgs` subcode

### Requirement: Discover Replay Control capabilities through Device

Device `GetServices` SHALL return the same Replay capabilities as the direct operation for the enabled Replay service when `IncludeCapability` is true.

#### Scenario: Request capabilities in the service listing

- **WHEN** a client sends Device `GetServices` with `IncludeCapability=true` or `1`
- **THEN** the Replay service entry includes its configured client-facing address and a Device `Capabilities` wrapper containing one Replay `Capabilities` element with the same attributes as the direct response

#### Scenario: Request service addresses only

- **WHEN** a client sends Device `GetServices` with `IncludeCapability=false` or `0`
- **THEN** the enabled Replay entry includes its namespace, address and version and omits the capabilities wrapper

#### Scenario: Discover services with Replay disabled

- **WHEN** Replay is disabled and a client requests Device `GetServices` with `IncludeCapability=true`
- **THEN** the service listing omits the Replay entry
