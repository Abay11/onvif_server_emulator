# Design

## Context

`PTZService` normalizes the configured nodes against the media catalog, constructs the shared controller with `ptz_state.json`, and installs the active profile routes. The WebUI selects the first usable bundled profile and reads presets and tours from that controller. Restore matches checkpoint entries by node and channel, and route setup validates tour ownership and effective position limits.

## Goals / Non-Goals

Keep the bootstrap data in the shipped configuration. Use the shared controller and its existing persistence path for ordinary PTZ operations.

## Decisions

### Store initial definitions at the root of `ptz.config`

Add an optional `InitialState` section with explicit node and channel identifiers, presets, and tours. Target `PTZNodeToken_1` on `Channel0` and give the tour to `ProfileToken0` (CH01 main stream). Keeping initial definitions outside the node templates prevents normalization from cloning them onto additional channels. The existing `ptz.config` packaging and schema entry already cover Docker, local startup, and copied test fixtures.

Use the existing state fields for preset coordinates and tour definitions so the controller can share parsing where the formats match. Keep initial definitions separate from live position and home configuration. Use the following stable definitions:

| Preset token | Name | Pan | Tilt | Zoom |
|---|---|---:|---:|---:|
| `preset-1` | Preset 1 | -0.50 | 0 | 0.20 |
| `preset-2` | Preset 2 | -0.25 | 0 | 0.20 |
| `preset-3` | Preset 3 | 0.00 | 0 | 0.20 |
| `preset-4` | Preset 4 | 0.25 | 0 | 0.20 |
| `preset-5` | Preset 5 | 0.50 | 0 | 0.20 |

Save `tour-1` as `Sequential Tour`. It references the five preset tokens in table order, uses the profile's default speed with a one-second dwell per spot, runs forward once, and has auto-start disabled.

### Apply defaults during startup

Use a missing checkpoint as the bootstrap condition. Resolve configured identities against the normalized nodes and startup profile routes before exposing definitions. Check capacity, unique tokens and names, coordinates, profile ownership, and ordered spot references. Validate the candidate as a unit before making it available to SOAP and WebUI. Leave the initial position and home to their existing settings.

The first normal checkpoint or successful durable PTZ mutation writes the resulting state in the existing checkpoint format. A configured set loaded on a pristine start is immediately usable before any write. Any existing checkpoint takes precedence, including one with empty definitions. Keep the existing logging path for unreadable checkpoints.

### Use the existing ONVIF contract

The preloaded data flows through the existing preset and tour operations. Verify the scoped tokens, positions, ordered spot details, idle status, and start behavior using the pinned [ONVIF PTZ Service Specification 26.06](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf), [PTZ WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver20/ptz/wsdl/ptz.wsdl), and [shared ONVIF XSD](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd).

## Risks / Trade-offs

- Customized deployments may copy the bundled file while using different routes or narrower limits. Skip initial definitions as a unit when their identities or limits fail validation, and log the cause.
- Existing PTZ tests may assume an empty controller. Use explicit empty-state fixtures for those tests and a pristine copy of the bundled files for the default-startup check.

## Migration Plan

Deploy the updated bundled configuration with the server. An upgrade with a checkpoint continues from its persisted state. Older configurations can omit `InitialState`. For rollback to a version with the previous configuration schema, deploy its `ptz.config` and retain the compatible checkpoint.
