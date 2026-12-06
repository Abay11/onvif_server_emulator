# Spec Delta

## ADDED Requirements

### Requirement: Read the Replay configuration

Replay Control SHALL accept an empty SOAP 1.2 `GetReplayConfiguration` request in the Replay service namespace using the `READ_MEDIA` access class. Its response SHALL contain one Replay `Configuration` element with one ONVIF types `SessionTimeout` element of type `xs:duration` reporting the current timeout.

#### Scenario: Read the default using the Replay default namespace

- **WHEN** an authorized client posts an empty `GetReplayConfiguration` using the Replay default namespace before any successful update in this server run
- **THEN** it receives HTTP 200 with `trp:GetReplayConfigurationResponse/trp:Configuration/tt:SessionTimeout` containing `PT60S`, even when the archive has no footage

#### Scenario: Read without the required access

- **WHEN** authentication is enabled and a caller lacks `READ_MEDIA` access
- **THEN** the service rejects the request under the configured ONVIF authentication and authorization policy

### Requirement: Update the Replay configuration

Replay Control SHALL accept SOAP 1.2 `SetReplayConfiguration` with the `ACTUATE` access class and one Replay `Configuration` containing one ONVIF types `SessionTimeout`. It SHALL accept durations equal to a whole number of seconds in the inclusive range 10 to 3600. A successful request SHALL atomically update the running server's timeout and return an empty Replay `SetReplayConfigurationResponse`.

#### Scenario: Round trip an update

- **WHEN** an authorized client sets `tt:SessionTimeout` to `PT1M30S`
- **THEN** it receives HTTP 200 with an empty `trp:SetReplayConfigurationResponse` and subsequent reads return `PT90S`

#### Scenario: Set either advertised boundary

- **WHEN** an authorized client sets `PT10S` or `PT3600S`
- **THEN** the setter succeeds and the getter reports the selected boundary

#### Scenario: Reject an unsupported timeout

- **WHEN** an authorized client submits a structurally valid request containing a duration outside the supported range, a fractional number of seconds, or a calendar-relative duration
- **THEN** Replay returns a SOAP Sender fault with nested subcodes `ter:InvalidArgVal` and `ter:ConfigModify` and retains the previous timeout

#### Scenario: Reject a malformed configuration request

- **WHEN** a caller supplies a wrong namespace, missing or duplicate required elements, an argument to the empty getter, or an invalid duration lexical form
- **THEN** the service returns the applicable ONVIF Sender fault and retains the previous timeout

#### Scenario: Reject a write without the required access

- **WHEN** authentication is enabled and a caller lacks `ACTUATE` access
- **THEN** the service rejects the write under the configured ONVIF authentication and authorization policy and retains the previous timeout

### Requirement: Apply the Replay session timeout

New replay RTSP sessions SHALL use the timeout current at their initial successful SETUP and signal it through the RTSP Session header. The timeout SHALL govern session inactivity and honor RTSP and RTCP keep-alives. Established replay sessions SHALL retain the timeout selected at their initial SETUP. Live sessions SHALL retain their live timeout policy.

#### Scenario: Set up replay before and after a write

- **GIVEN** a replay session has already been established
- **WHEN** an authorized client changes the timeout and starts another replay session
- **THEN** the new replay session advertises and uses the updated timeout, the existing session retains its prior timeout across additional track SETUPs, and live sessions keep their own timeout policy

#### Scenario: Renew or expire an idle replay session

- **WHEN** a replay session receives qualifying RTSP or RTCP keep-alive traffic before its inactivity timeout
- **THEN** it remains usable beyond its original deadline
- **AND** after inactivity exceeds its timeout and session cleanup runs, a request using the expired session identifier receives RTSP `454 Session Not Found`

#### Scenario: Discover the supported timeout range after an update

- **WHEN** the current timeout changes and a client requests Replay capabilities directly or via Device `GetServices` with capabilities included
- **THEN** both responses report the same static lower and upper bounds in seconds

## MODIFIED Requirements

### Requirement: Query Replay Control capabilities

The enabled Replay Control service SHALL accept empty SOAP 1.2 `GetServiceCapabilities` requests in the `http://www.onvif.org/ver10/replay/wsdl` namespace at its advertised endpoint using the `PRE_AUTH` access class. The response SHALL contain exactly one Replay `Capabilities` element inside the Replay `GetServiceCapabilitiesResponse`.

#### Scenario: Query capabilities with the Replay default namespace

- **WHEN** a client sends an empty `GetServiceCapabilities` with the Replay namespace declared as its default namespace
- **THEN** the service returns HTTP 200 and a SOAP 1.2 response with unqualified boolean attributes `ReversePlayback="false"` and `RTP_RTSP_TCP="true"` on the Replay `Capabilities` element
- **AND** the response includes the unqualified attribute `SessionTimeoutRange="10 3600"` and omits `RTSPWebSocketUri`

#### Scenario: Query capabilities before authentication

- **WHEN** authentication is enabled and a client sends a valid prefixed Replay request without credentials
- **THEN** Replay returns the same capability values without an authentication challenge, even when the archive has no footage

#### Scenario: Send the operation in a different namespace

- **WHEN** a client sends an operation named `GetServiceCapabilities` in a different service namespace to the Replay endpoint
- **THEN** Replay returns a SOAP Sender fault with the `ter:TagMismatch` subcode

#### Scenario: Send an argument to the empty operation

- **WHEN** a client includes a child element inside Replay `GetServiceCapabilities`
- **THEN** Replay returns a SOAP Sender fault with the `ter:InvalidArgs` subcode
