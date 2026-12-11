# Design

## Context

`DeviceIOService` registers shared `IoHandler` instances. The common SOAP dispatcher applies the selected handler's access class. `GetDigitalInputs` reads the running inventory, which can differ from the pending inventory saved for restart. The controller already serializes configuration updates, persists each candidate before publishing it, and uses the resulting snapshots to drive status and event delivery. See [the proposal](proposal.md).

## Goals / Non-Goals

Use the existing DeviceIO request path, controller, persistence and authentication policy for per-input idle polarity.

## Decisions

- Register `GetDigitalInputConfigurationOptions` in the DeviceIO `IoHandler` list and assign `READ_SYSTEM` explicitly in `IoAccess`. The shared dispatcher applies the configured Digest or WS-Security policy. Use `ReadOperation`, `CheckAction`, and `ArgumentReader` with the DeviceIO message namespace `http://www.onvif.org/ver10/deviceIO/wsdl`. A supplied SOAP action uses `http://www.onvif.org/ver10/deviceio/wsdl/GetDigitalInputConfigurationOptions`. Dispatch also accepts the body operation when the client omits the action.
- Read at most one `Token` of type `tt:ReferenceToken` with the existing 64-character text limit and call `Finish()`. Resolve a supplied token against a single running snapshot and emit `s:Sender / ter:InvalidArgVal / ter:NoConfig` through the existing SOAP fault writer when it is absent from the inventory. An explicitly empty token is a supplied reference. Omission selects the same device-wide option for any inventory size.
- Serialize one `tmd:DigitalInputOptions` containing two `tmd:IdleState` elements with `open` and `closed`. Read the configured polarity from the running input inventory when serializing the unqualified `IdleState` attribute in `GetDigitalInputs`. Both capability responses use the shared `DeviceIOCapabilities` function to report `DigitalInputOptions=true`.
- Register `SetDigitalInputConfigurations` under `ACTUATE`. Use the DeviceIO message namespace and the lowercase action URI `http://www.onvif.org/ver10/deviceio/wsdl/SetDigitalInputConfigurations`. Accept the SOAP body operation when the action is omitted. Parse one or more DeviceIO `DigitalInputs` elements with an unqualified `token` attribute and optional unqualified `IdleState` attribute. Omitted `IdleState` leaves that input's setting in place. Return HTTP 200 with an empty `tmd:SetDigitalInputConfigurationsResponse` on success.
- Validate the complete batch before changing state. Resolve all supplied tokens against the running input inventory within the controller's serialized update. Report unknown tokens as `s:Sender / ter:InvalidArgVal / ter:NoConfig`. Report invalid settings, including a duplicate input token, as `s:Sender / ter:InvalidArgVal / ter:SettingsInvalid` with the offending token. Persist a single candidate in the existing I/O state file before publishing any changes. Read old state files with a default of `open`. A batch that leaves settings unchanged requires no write.
- For a wired input, aggregate the physical contacts using the existing rule that any closed link closes the effective contact. Compare that contact with the configured idle polarity to derive the logical state. Manual pulses and unwired simulation report logical activity. Refresh once after commit so PullPoint and RTSP metadata publish transitions only when a logical state changes.

## Risks / Trade-offs

- The DeviceIO 22.06 prose summary and the pinned WSDL differ in the response type and cardinality. Use the prose for access, lookup semantics and faults. Use the pinned WSDL for the XML structure. In that WSDL, both `DigitalInputOptions` and `IdleState` are DeviceIO elements and `tt:DigitalIdleState` supplies the value type.
- Document the optional saved field, the meaning of `LogicalState` with both polarities, and the SOAP read and write workflow in `docs/DEVICE_IO.md`. Cover old configurations and wired inputs in tests to verify that the default `open` polarity preserves existing behavior.

The change follows the repository's existing DeviceIO 22.06 contract (§§5.7.2–5.7.3) and Core 26.06 access policy (§8.6), using the pinned 26.06 wire bundle. The embedded DeviceIO schema is 21.06, the shared types XSD is 25.12, and the common XSD is 25.06.
[DeviceIO specification](https://www.onvif.org/specs/2206/ONVIF-DeviceIo-Service-Spec-v2206.pdf)
[Core specification](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf)
[DeviceIO WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/deviceio.wsdl)
[Device Management WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/device/wsdl/devicemgmt.wsdl)
[ONVIF types XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd)
[Common XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/common.xsd)
