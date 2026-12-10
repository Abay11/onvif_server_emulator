# PTZ configuration

The PTZ service takes node definitions from `ptz.config` and configuration tokens
from `channels.config`. A channel can use a matching node definition by token.
When there is no matching entry, the first node definition supplies the channel
node's settings. Its token comes from the channel catalog. Legacy media
catalogs require matching node tokens. A node belongs to a single channel.

The supported spaces use the ONVIF generic position, translation, velocity, and
speed URIs. Pan, tilt, translations, and velocities use the interval −1 to 1.
Absolute zoom and speeds use 0 to 1. Configured ranges must be ordered and
finite. Absolute limits must lie within the corresponding node ranges.
Older configurations inherit missing generic spaces and their defaults.
Explicit defaults must use the corresponding node space. Each configuration
requires a timeout range under `PTZConfigurationOptions` with the same token.
The bundled range is one through 100 seconds and the default is ten seconds.
Durations use XML day and time components, including fractional seconds.

The message contract is the [ONVIF PTZ 26.06 specification](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf),
the [PTZ WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver20/ptz/wsdl/ptz.wsdl),
and the [shared ONVIF types XSD](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd).

## Motion and state

`GetStatus` reports a single position and movement sample with a UTC timestamp.
All profiles attached to the same node address one simulated head. Independent
channel nodes advance separately. Add and remove PTZ associations through the
Media or Media2 service. A fixed profile can change configurations and remains
protected against deletion.

Moves return as soon as the controller accepts them. Each axis travels at up
to one normalized coordinate unit per second. Absolute and relative moves use
the configured speed unless a request supplies one. A zero speed stops the
affected axis. Relative targets are bounded by the configuration limits.
Continuous moves integrate signed velocity and stop at the limit or timeout.
Omitted groups retain their movement. The two optional `Stop` filters default
to true. SetConfiguration always persists accepted values, independent of the
deprecated `ForcePersistence` flag.

A preset captures the stationary position. Names, when supplied, must be
unique within a node. `HomeSupported` enables home operations and
`FixedHomePosition` protects a configured home from writes. `StartingPosition`
and `HomePosition` accept `pan`, `tilt`, and `zoom` in the node's absolute
ranges. A fixed home defaults to the starting position. A writable home is
available after the first successful set or when a home position is configured.

### Bundled presets and tour

On startup without a `ptz_state.json` checkpoint, the optional `InitialState`
section in `ptz.config` loads saved definitions for `PTZNodeToken_1` on
`Channel0`. Both streams on that node share the presets below. Startup uses
the node's configured starting position.

| Token | Name | Pan | Tilt | Zoom |
| --- | --- | ---: | ---: | ---: |
| `preset-1` | Preset 1 | -0.50 | 0 | 0.20 |
| `preset-2` | Preset 2 | -0.25 | 0 | 0.20 |
| `preset-3` | Preset 3 | 0.00 | 0 | 0.20 |
| `preset-4` | Preset 4 | 0.25 | 0 | 0.20 |
| `preset-5` | Preset 5 | 0.50 | 0 | 0.20 |

CH01 main stream (`ProfileToken0`) owns Sequential Tour (`tour-1`). Select
**Start** in the PTZ WebUI or send ONVIF `OperatePresetTour` with `Start` to
run it. It visits the five presets in table order at the profile's default
speed, dwells for one second at each, then returns to idle after one pass.

An existing checkpoint takes precedence, including one with empty definitions.
Edits and deletions saved in the checkpoint survive restart. Older configurations
can omit `InitialState` to start with empty lists when no checkpoint exists.
If the initial definitions are incompatible with the active node or profiles,
the server logs the reason and skips the entire set.

The emulator atomically replaces `ptz_state.json` in the configuration
directory. Preset, home, and tour definition requests save before reporting
success. Position is saved at stops and arrival, approximately every two
seconds during sustained travel, on normal termination, and before application
reboot. After an abrupt termination, travel since the last checkpoint may be
lost. Restart restores saved positions and definitions for the matching node
and channel identities, starts with idle axes and accessory defaults, and
evaluates configured auto-start tours. Save errors during autonomous motion
are logged and retried. Video framing stays fixed during simulated movement.

SOAP, the [PTZ administration page](WEB_UI.md#ptz), and the tour scheduler
resolve live profiles through the shared media catalog. The administration API
also verifies the requested channel before accessing the controller. Position,
presets, home, and accessories belong to the node. Tours belong to the
profile. The browser observes recall outcomes, tour travel and dwell, and
washing activity from the controller. These observations reset at restart.

## Preset tours

`MaximumNumberOfPresetTours` sets the node's capacity. Each tour belongs to the
profile that created it. Profile deletion or PTZ detachment retires its tours.
A tour supports up to 64 spots referring to a preset on the same node, a saved
home, or explicit coordinates. Spots can override speed and dwell for zero
through 3,600 seconds. The default dwell is one second. A tour may run forward
or backward, up to 10,000 loops or 24 hours, and finishes when the first
specified recurrence limit is reached. With both limits omitted, it continues
until interrupted.

`Start` starts a tour or restarts a running tour. Starting a paused tour
resumes its current spot. `Pause` freezes travel and dwell. A node permits one
running or paused tour and one auto-start selection. Setting a new auto-start
selection clears the previous one. Explicit start and stop clear the affected
tour's auto-start flag. Pause and resume preserve it.

SOAP retains the ONVIF PTZ 26.06 empty `CreatePresetTour` flow. The browser
commits a complete tour in one write before publishing its initialization event.
Browser updates and deletes compare a version of the saved definition under
the controller lock. Motion and tour progression leave those versions stable.
The browser's Resume command uses the same paused-tour `Start` transition.
See [PTZ 26.06 §§5.3–5.8 and §5.11](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf)
and the pinned message contract above.

## Accessories

Each node's `AuxiliaryCommands` lists the exact strings accepted by
`SendAuxiliaryCommand`. The bundled node implements the nine reserved commands
from the [ONVIF Core 26.06 specification, §8.7](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf).
`tt:Wiper`, `tt:Washer`, and `tt:WashingProcedure` accept `|On` and `|Off`.
`tt:IRLamp` also accepts `|Auto`. Starting the washing procedure runs the
washer for one second and the wiper for three seconds. The off command
cancels the procedure. `osrv:Heater`, `osrv:Fan`, `osrv:VisibleIlluminator`
and `osrv:Defogger` each support optional `|On` and `|Off` catalog entries.
These commands update software state independently of movement.

## Event topics

- `tns1:PTZController/PTZPresets/{Invoked,Reached,Aborted,Left}` reports preset
  recall and departure with `PTZConfigurationToken`, `PresetToken`, and
  `PresetName`.
- `tns1:PTZController/PTZPresetTours/Configuration` is a property keyed by
  `ProfileToken` and `PresetTourToken`. It includes `StateChange` and a
  structured `PresetTour` item. PTZ 26.06 §5.11.2 calls the type
  `tt:PTZPresetTour`. The TopicSet declares `tt:PresetTour`, the type in the
  shared 26.06 XSD and PTZ WSDL. [PTZ 26.06](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf)
  [Pinned WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver20/ptz/wsdl/ptz.wsdl)
  [Pinned XSD](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd)
- `osrv:PTZ/Movement` is a property keyed by `NodeToken`. It reports
  `Pan`, `Tilt`, `Zoom`, `PanTiltMoveStatus`, and `ZoomMoveStatus` on
  movement transitions and synchronization.
- `osrv:PTZ/Auxiliary` reports accepted accessory requests with
  `NodeToken`, `Accessory`, `Command`, and `Mode`.

The extension topic namespace is `urn:onvif-server-emulator:topics`.

## Verification

Run the controller and existing regression tests with the [development
container](../BUILD.md#reusable-development-environment). Prepare the pinned
contract cache outside the checkout, then run the integration test inside the
container with the cache mounted. The server and smoke client use the same
container network namespace. A root container can trust the mounted cache
checkout with a Git setting scoped to the test process.

```bash
python3 experiments/rtsp_metadata/contract.py --prepare --release 26.06 /tmp/osrv-ptz-contract
GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0=/contract/specs \
  ONVIF_ADVERTISED_IPV4=127.0.0.1 ONVIF_DISCOVERY_INTERFACE_IPV4=127.0.0.1 \
  python3 unit_tests/ptz_smoke.py --binary build/main --contract /contract --network-smoke
```

The smoke test creates disposable configurations. It checks the bundled
definitions through WebUI and SOAP, recalls a preset, and observes all five tour
visits and the return to idle. It also checks Media and Media2 PTZ associations
across two channels, edited definitions, selected SOAP messages against the
pinned WSDL and imports, PullPoint filtering, and restart. The network option
also runs the general network and Event delivery suites on loopback.
