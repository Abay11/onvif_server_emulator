# Design

## Context

`replay_control_service.cpp` uses the shared SOAP dispatcher and currently registers `GetReplayUri` with `READ_MEDIA`. The dispatcher matches operation names by local name. The shipped `device.config` advertises `/onvif/replay_service`, and `replay_control.config` already defines `trp`. Device `GetServices` already uses a shared serializer for Recording Search capabilities.

## Goals / Non-Goals

- Use the existing Replay route and SOAP helpers for capability discovery. The operation reads no recording data and does not create an RTSP session.
- Limit the change to capability discovery. Replay configuration operations and new playback features are outside this change.

## Decisions

- Register `GetServiceCapabilities` with `PRE_AUTH` in `ReplayControlService`. Resolve the operation QName through in-scope namespace declarations so both the supplied default-namespace request and prefixed clients work. Check the empty operation content and use the standard SOAP Sender subcodes `ter:TagMismatch` for an incorrect operation namespace and `ter:InvalidArgs` for unexpected content. Keep those checks local to this handler because the shared dispatcher routes existing operations by local name.
- Build the Replay namespace and capabilities tree in the Replay service code and reuse them in Device `GetServices`. Populate the existing Device capabilities wrapper only for an enabled Replay entry when the client requests details. Use the existing configuration and HTTP/HTTPS address selection for the Replay entry.
- Serialize `ReversePlayback="false"` and `RTP_RTSP_TCP="true"` as unqualified attributes. `ArchiveReplay.cpp` rejects reverse scale and the recording storage smoke already sets up interleaved RTP over RTSP/TCP. Omit the optional timeout range because Replay uses the RTSP default. Omit the optional WebSocket URI because the emulator has no Replay WebSocket transport.

## Risks / Trade-offs

- The schema alone cannot verify the meaning of advertised values. Check the exact attribute values and retain the existing interleaved RTP playback coverage.
- Valid default-namespace XML can be dispatched by name even if namespace resolution is missing. Cover both forms of the valid operation and a same-named request with the wrong namespace.

## Protocol references

- Replay Control 21.12 defines the access class and capability semantics. The Replay WSDL defines the empty request, the SOAP 1.2 action `http://www.onvif.org/ver10/replay/wsdl/GetServiceCapabilities`, the qualified response elements and the optional attributes. The WSDL imports the ONVIF types XSD for `tt:FloatList`. [Replay Control 21.12 §5.5](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf) · [Replay WSDL](https://github.com/onvif/specs/blob/development/wsdl/ver10/replay.wsdl) · [ONVIF types XSD](https://github.com/onvif/specs/blob/development/wsdl/ver10/schema/onvif.xsd)
- The Device capabilities wrapper and generic SOAP faults follow Core 26.06. Run schema validation with the repository's existing ONVIF 26.06 contract bundle, including the Device WSDL and the Replay schema extracted from its WSDL. [Core 26.06 §§5.8.2 and 8.1.2.2, Annex C](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf) · [Device WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/device/wsdl/devicemgmt.wsdl)
