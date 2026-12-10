# Design

## Context

`onvif_services/ptz_service.cpp` acknowledges ContinuousMove, RelativeMove and Stop without consuming their inputs. Its node data advertises velocity and speed spaces, while its configuration writer omits absolute defaults and pan/tilt limits. The supplied run exposes failures around absolute capability discovery, presets and home. Successful movement acknowledgements do not establish that coordinates changed.

Media and Media2 already use `fillPtzConfig` for profile output. `MediaProfilesManager` and `ChannelTopology` provide the shared catalog and channel ownership, including `CompatiblePtzNodes`. The Event service already supports structured notification data and current-property snapshots through `EventSource`. The [proposal](proposal.md) and [delta](specs/onvif-ptz-control/spec.md) define the intended behavior.

The contract uses PTZ 26.06 §§5.1–5.11, Core 26.06 for access, events and §8.7 auxiliary names, Media 24.12 and Media2 26.06 for profile associations. [PTZ 26.06](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf), [Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf), [Media 24.12](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf), [Media2 26.06](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf).

Use the June 2026 interface set, including imports, for message validation. Keep references as links. [PTZ WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver20/ptz/wsdl/ptz.wsdl), [Media WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/media/wsdl/media.wsdl), [Media2 WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver20/media/wsdl/media.wsdl), [Event WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/events/wsdl/event.wsdl), [Device WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/device/wsdl/devicemgmt.wsdl), [ONVIF types XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd), [common XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/common.xsd).

Use the WSDL for the wire shape where the prose gives different identifiers. In particular, `GetPresetTourOptionsResponse` contains `Options`, typed as `tt:PTZPresetTourOptions`. Use PTZ §5.8 for operation semantics and faults. [PTZ WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver20/ptz/wsdl/ptz.wsdl), [PTZ 26.06](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf).

## Goals / Non-Goals

**Goals**

- Keep command validation, physical simulation and SOAP serialization independently testable.
- Use one source of truth for current coordinates, activity and notifications across profiles.
- Define a coherent snapshot for a future OSD consumer to read per node or resolved video source.

**Non-Goals**

- Video reframing, OSD rendering, geographic movement, object tracking and physical accessory output are outside this change.

## Decisions

### Resolve profile ownership before entering the controller

The server context owns the controller and injects it into PTZ handlers. Resolve each SOAP operation from a consistent media-catalog snapshot, including the profile, its PTZ configuration, the node and channel owner. Key kinematics, presets, home and accessory state by the stable node token. Key tour definitions by the owning profile and tour token while arbitrating execution per node. This models shared heads when multiple profiles address a node and isolates independent channels. Capture routing and originating tokens when a command is accepted so asynchronous events retain the correct identity.

Reuse the shared catalog validation and serialization for Media and Media2 profile reads and associations. Implement the association operations defined in each WSDL, including Media `AddPTZConfiguration` and `RemovePTZConfiguration` and Media2 `AddConfiguration` and `RemoveConfiguration` with the PTZ type. Refresh association-dependent state when a profile is detached or deleted so an orphaned tour cannot continue or auto-start.

### Advance one normalized position model from monotonic time

Represent each node's canonical coordinates in the ONVIF generic absolute spaces. Map each enabled URI explicitly to its range and conversion. Represent pan/tilt and zoom commands independently, within the originating configuration's effective limits. Validate finite values, URI categories, range bounds, duration syntax and supported defaults before replacing a command. Serialize the exact WSDL/XSD names and element order, including `DefaultAbsolutePantTiltPositionSpace` in the shared XSD, optional groups, and repeatable node space elements. Derive Device and PTZ capability output from the same feature description.

Use elapsed monotonic time to advance the current position. Use a server-owned scheduler for arrivals, axis boundaries, timeouts, tour dwell and auxiliary completion. Advance before applying a new command so replacement starts from the actual position. Take UTC from the wall clock for samples and events. Serialize each node's transitions and their event ordering. A generation or equivalent cancellation guard keeps superseded callbacks from updating the node. Inject a clock for deterministic tests and stop and join timer work before releasing dependencies.

### Persist durable changes and checkpoint coordinates

Keep versioned state in a separate file under the configuration directory. Save preset, home and tour writes atomically before reporting success. Checkpoint position when motion settles or is stopped, periodically during sustained motion, and at orderly shutdown. A crash can lose travel since the most recent checkpoint. Committed definitions and the last valid position are restored by stable identity. Start with idle axes and accessory defaults, then evaluate eligible configured auto-start tours. Preserve any previous valid checkpoint on a write failure and log failed autonomous saves for retry.

Read legacy files using their existing configuration identities. Add matching space definitions and defaults to the bundled topology and the legacy fallback. Validate catalog references and new fields in the loader and schemas. Keep existing explicitly configured spaces where supported by the model. Report unsupported configured spaces or inconsistent references during configuration validation.

### Run tours and presets through the same scheduler

A preset recall uses the same target movement as absolute travel with a recall context containing the token and name. Track an accepted recall until arrival or interruption, then track the reached preset until departure. Derive tour status from execution. Resolve each spot through the normal preset, home or position lookup and start dwell at arrival. Honor forward and backward direction, recurrence count and duration, and the auto-start flag rules in PTZ §5.8.8. Keep one auto-start selection and one executing tour per node. A conflicting start returns the applicable fault. For emulator arbitration, a manual move or explicit stop affecting a touring axis ends the affected tour, preserving the movement of any axis the SOAP command leaves untouched. A paused tour retains its current spot. Profile removal or detachment ends execution and removes that profile's event properties. Validate reference changes so the scheduler cannot read a stale spot.

### Define accessory effects and publication from committed state

Implement the nine Core reserved command strings for wiper, washer, washing procedure and IR lamp. Model the wiper and washer as switches, IR lamp as Off, On or Auto, and the washing procedure as a timed sequence that can be cancelled. Add configurable emulator-defined on/off accessory pairs for heater, fan, visible illuminator and defogger, with a documented exact-string catalog. Each advertised command has a defined state effect and SOAP response. Auxiliary activity is tracked alongside motion and tours, so a concurrent accessory action does not hide their status. The PTZ operation uses the PTZ node's command catalog and PTZ response shape.

Send committed transitions through `EventSource`. The standard preset topics use the originating PTZ configuration token and preset data. Tour messages use the owning profile and tour token with `StateChange` and a structured `PresetTour` item typed as `tt:PresetTour`. The pinned 26.06 WSDL and XSD use that type name, while PTZ §5.11.2 calls it `tt:PTZPresetTour`. Register the tour property snapshot so initial and explicit synchronization reflect current state, and serialize deletion using the previously committed tour data. Advertise the standard topics and extension topic schemas in `GetEventProperties`, including the configured response-file path. Use the emulator namespace `urn:onvif-server-emulator:topics` for movement properties and auxiliary action occurrences. Publish movement on state transitions and provide an initialized movement property for subscribers. Include normalized coordinates and per-group status in movement messages and accessory identity, command and resulting mode in auxiliary messages. Route each event with the resolved video source where the existing Event source uses it.

## Risks / Trade-offs

- A read concurrent with a timer or SOAP command must see a single sample. Commit transitions and capture immutable snapshots within the controller's synchronization boundary, then enqueue ordered notifications without holding cross-component locks.
- Profile attachment or capability serialization can drift from runtime validation. Build these from the same catalog and node description and check wire responses through both media endpoints.
- Restart or topology edits can invalidate saved references. Validate persisted state against active identities and ranges, diagnose unusable entries, and prevent stale timers or events from targeting newly resolved profiles.
- Simulation uses normalized travel rates and software accessory modes. Document the bounds, timing, checkpoint policy and emulator topics so clients can interpret the results.

## Migration Plan

Load existing topology and PTZ files with stable identities, then introduce the bundled generic spaces and validated capability settings. Initialize a missing state file from the configured starting position and empty preset and tour data. Persist runtime data independently of the media profile catalog. To roll back, restore the previous executable and configuration and retain the saved PTZ state file for a later upgrade.
