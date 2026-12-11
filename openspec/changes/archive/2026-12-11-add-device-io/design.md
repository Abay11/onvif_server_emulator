# Design

## Context

`ServerConfigs::digital_inputs_` loads the device-wide DigitalInputs list from `device.config`. `DInputEventGenerator` owns the timer behavior and inverts enabled inputs. The Detectors administration code exposes the corresponding global controls alongside channel analytics. `DeviceIOCapabilities` already counts inputs from that list. DeviceIO currently registers media-source inventory and capabilities, and Device Management has a stub `GetRelayOutputs`.

`EventSource` already distributes live notifications and property synchronization to PullPoint and the RTSP metadata bridge. `OsdCatalog` persists per-source overlays, `OsdUi` exposes the catalog to the channel editor, and `OsdRenderer` combines committed layers with live PTZ snapshots before JPEG encoding. The current Plain OSD extension carries ordered dynamic fields.

## Goals / Non-Goals

**Goals**

- Use one authority for physical contacts, logical states, and token identity, with a consistent read snapshot for the browser and renderer.
- Keep advertised inventory stable while the device is running and allow state and wiring changes during that lifetime.
- Preserve the existing channel topology, source-specific OSD associations, shared Event delivery and applicable authentication paths.

## Decisions

### Device-owned inventory and durable configuration

Own a single I/O controller through shared server context and initialize it before handlers, Event subscriptions and RTSP consumers. Use one durable, revisioned configuration for port definitions, generated-token allocation, links, legacy simulation preferences and persisted relay settings. Bootstrap from legacy `device.config` and `event.config` when the saved I/O configuration is absent. Reuse the WebUI persistence conventions for atomic file replacement and retryable conflicts. Keep a monotonic token allocator so old OSD bindings cannot reattach to another port.

Seed relay definitions from the optional top-level `RelayOutputs` inventory in `device.config`. The bundled file supplies two stable relay tokens, each configured as bistable and normally open. A legacy configuration without relay definitions seeds zero relays. A saved I/O configuration takes precedence over the seed, including a saved zero count. Reserve the seed tokens in the allocator so a retired token cannot be issued again.

Apply count changes at restart because DeviceIO 22.06 §5.9 defines capabilities as static during operation and the emulated port count represents hardware. Keep running and pending counts distinct in the editor. Save wiring for running ports immediately, preserve it for surviving tokens at restart, and discard links to retired tokens on activation. Allocate new port tokens to the committed inventory deterministically. Serialize live settings writes with pending WebUI saves so a successful SOAP settings change survives restart. Runtime actuation, manual pulses and periodic tick state restart from configured idle or initial values.

### State transitions follow contact semantics

Store the relay logical state separately from its physical contact. The idle-state configuration sets the inactive contact, and activation reverses it. A bistable relay holds its logical state. A monostable activation arms a steady-clock return to inactive. Re-activation refreshes its deadline without duplicating an unchanged property. Explicit deactivation or settings changes invalidate the old deadline. Re-evaluate the contact after settings changes, including changes to normally open or normally closed behavior.

Model wiring as parallel contacts. Any closed linked contact or current manual pulse activates an input. An unwired input uses its legacy initial or simulated baseline plus any manual pulse. Pause automatic toggling while wired or during its manual pulse and resume normal scheduling on release. Use an approximately two-second pulse and refresh browser status faster than the pulse so the LED is visible. An active input reports why Run once is unavailable. A live wiring edit recomputes affected input states at commit.

Serialize SOAP commands, wiring updates, timer expirations, and event initialization or synchronization on the same Event executor, with shared immutable read snapshots for other consumers. Publish transitions once per effective property change and retain order within a relay operation. Use UTC for notification timestamps and monotonic time for deadlines. Own timers through the controller lifecycle and cancel them during shutdown.

### ONVIF service and event contract

| Surface | Planned contract |
| --- | --- |
| DeviceIO | `GetDigitalInputs` uses READ_SYSTEM. `GetRelayOutputs` uses READ_MEDIA. `GetRelayOutputOptions` and `GetServiceCapabilities` use PRE_AUTH. `SetRelayOutputSettings` and `SetRelayOutputState` use ACTUATE. Advertise the real supported modes, delay values and counts. Keep optional `DigitalInputOptions` false or omitted, so input LogicalState describes circuit closure. |
| Device Management | Implement the Core compatibility relay list, settings and actuation through the same controller. Reflect the running counts in Device `GetCapabilities` legacy I/O fields where the XSD defines them, and share the DeviceIO capabilities serializer with `GetServices(IncludeCapability=true)`. |
| Event | Register both property topics under `tns1:Device/Trigger`. Use `DigitalInput` with `InputToken` and boolean `LogicalState`, and `Relay` with `RelayToken` and `tt:RelayLogicalState` `active` or `inactive`. Use one snapshot for Initialized properties and transition batches for Changed properties. A physical contact change with the same relay logical state still recomputes linked input events. |
| Media and Media2 | Use the standard metadata configuration and filtering path for I/O properties over RTSP. Publish the same device-level properties across matching profiles, independent of channel. Media service WSDLs provide metadata configuration for this path. |
| Media2 OSD | Keep I/O selections in the emulator extension of a Plain OSD. Standard OSD operations and type names apply. |

Verify each wrapper, child name, namespace, action, access class, duration and fault using the applicable service definitions before handler changes. DeviceIO has no relay state getter. The listed relay objects hold settings, and the Event property carries current logical state. Preserve the existing standard Digital Input topic in bundled configurations. If a configuration used a custom topic override, document migration to the standard topic and update its matching filters.

Normative references and schema baseline

- [DeviceIO 22.06 §§5.6–5.7 and 5.9–5.10](https://www.onvif.org/specs/2206/ONVIF-DeviceIo-Service-Spec-v2206.pdf) and [DeviceIO WSDL from the 26.06 bundle](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/deviceio.wsdl).
- [Core 26.06 §§8.1.2, 8.6 and 9](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf), [Device Management WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/device/wsdl/devicemgmt.wsdl), [Event WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/events/wsdl/event.wsdl), [ONVIF types XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd) and [common XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/common.xsd).
- [Media 24.12 §5.10](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf), [Media WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/media/wsdl/media.wsdl), [Media2 26.06 §§5.2.8 and 5.9](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf), [Media2 WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver20/media/wsdl/media.wsdl) and [Streaming 26.06](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf).

Use the same pinned 26.06 WSDL/XSD release bundle as the repository's contract tooling. Record each file's embedded schema version where it differs from the publication version and resolve its imports when validating. References are kept as links.

### WebUI and dynamic overlay bindings

Follow the existing administration page pattern in `AdminUi`, with section scripts, session checks, same-origin mutations and dirty-navigation handling. Serve topology revisions and lightweight live state independently so refreshes cannot erase configuration drafts. Keep controls for the existing periodic digital-input simulation under Input / Output and remove its presentation from the Detectors section. Use text labels alongside the LED and contact graphic.

Display and edit the mode, idle state and monostable delay for each running relay. Save relay settings through the same revisioned configuration as virtual links so a SOAP settings change invalidates a stale WebUI draft. Provide explicit Activate and Deactivate commands for the selected token. Serialize these commands with SOAP actuation on the Event executor. Actuation remains transient and independent of configuration saves. The controller's existing transition publisher supplies relay and linked-input properties to matching PullPoint and Media or Media2 metadata subscribers, including changes caused by monostable expiry.

Continue using the OSD catalog and its source association. Extend its existing extension namespace with ordered typed field entries carrying an input or relay token. Populate editor choices and Media2 extension options from the running inventory. Preserve a stored retired binding on unrelated edits and report it as unavailable in the UI and renderer. Validate new bindings at save time. Leave the literal Plain text and standard style and position fields available to ordinary Media2 clients.

Read one device I/O snapshot per render callback that needs it and use the existing text surface cache. Build encoded-source sharing keys from the applicable field selections and presentation settings. A port transition refreshes the rendered text in the existing producer without changing an RTSP mount, OSD catalog revision or encoding identity.

### Channel video input

An optional `videoSource.input` object in `channels.config` selects synthetic or
file-backed video for that channel. An omitted object inherits the device-wide
`fileStreaming` value. File mode takes an absolute path visible to the emulator
and reuses the JPEG still and sequence validation and pipeline. The NVR Channels
editor saves this selection through the existing restart workflow. Profile
mounts select the input by the owner of their video source configuration. The
manual RTSP aliases use the global video input.

The mixed-source validation opens profiles on two channels of one instance,
with one synthetic input and one JPEG file input. A relay command updates the
OSD of both open streams. Matching synthetic profiles retain the shared
encoded producer.

## Risks / Trade-offs

- A short pulse can occur between status samples. Use the pulse interval and refresh cadence together and test browser and decoded-video visibility.
- Settings and timer callbacks can race. Compare deadlines or generations before returning a relay to idle and cover restart and shutdown in tests.
- A relay command can fan out to multiple inputs. Recompute from the committed wiring snapshot and publish only changed properties through the existing independent queues.
- Port removal can leave references in existing OSD and external automation. Retain the retired token in saved OSDs as unavailable and never recycle it.

## Migration Plan

1. On first startup without a saved I/O state file, seed inputs, relay definitions and simulation settings from the configuration. The bundled configuration starts with two relays, and legacy configurations without relay definitions start with zero. Existing saved I/O state takes precedence.
2. Persist count and wiring changes through the Input / Output page. Restart using the existing workflow to activate count changes and rediscover the device from clients that cache capabilities.
3. Document that a rollback to an older binary uses its original legacy configuration and that a config backup is needed to exercise rollback with the original settings. Keep the saved I/O state for later re-upgrade.
