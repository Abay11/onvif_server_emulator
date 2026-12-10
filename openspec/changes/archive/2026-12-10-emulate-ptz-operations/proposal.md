# Proposal

## Why

The emulator advertises PTZ nodes and configurations, but its movement handlers acknowledge requests without changing position. ONVIF clients need a usable PTZ service and consistent notifications, and a future OSD needs access to the same live state.

## What Changes

- Implement asynchronous absolute, relative, and continuous moves, selective stop, and position and movement status. Publish supported node spaces, defaults, limits, and timeouts consistently.
- Add preset creation, update, lookup, recall and removal, plus fixed and configurable home positions.
- Implement all seven preset tour operations, including execution, pause, restart, stop, and automatic touring.
- Simulate all ONVIF Core reserved auxiliary commands and provide a configurable, documented command catalog for additional simulated accessories.
- Share the controller across Media and Media2 profiles associated with the same PTZ node. Retain the last checkpointed position, presets, home and tour definitions across restart.
- Emit standard preset and tour events and documented emulator events for movement and auxiliary activity. Expose a read-only controller snapshot with coordinates, movement, preset, active tour and auxiliary activity for future OSD.

## Capabilities

### New Capabilities

- `onvif-ptz-control` covers PTZ discovery, stateful control, persistence, the Media and Media2 profile contract, and event delivery.

### Modified Capabilities

## Impact

Affects the PTZ SOAP service, channel and media configuration catalogs, Media and Media2 profile associations, service capabilities, and the shared Event source. The controller simulates position and accessories in software. Video framing and OSD rendering are outside this change.
