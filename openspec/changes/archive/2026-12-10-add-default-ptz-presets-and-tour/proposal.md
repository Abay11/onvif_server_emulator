# Proposal

## Why

A clean installation opens the PTZ page with empty preset and tour lists. Shipping a ready-to-run sweep makes preset recall and tour operation available immediately through the WebUI and ONVIF.

## What Changes

- Ship five named presets with distinct positions in ascending pan order for the bundled PTZ node.
- Ship one saved tour for the bundled main-stream profile. It visits all five presets in order, starts on command, and finishes after one pass.
- Load the shipped definitions when starting without a PTZ checkpoint. Existing checkpoints retain authority over saved definitions, including deliberate deletions.

## Capabilities

### New Capabilities

### Modified Capabilities

- `onvif-ptz-control` adds initial saved preset and tour definitions for the bundled configuration and specifies their interaction with persisted state.

## Impact

- The bundled configuration and PTZ controller startup will provide the initial definitions. The PTZ WebUI and SOAP clients will read them through the existing controller.
- PTZ configuration documentation and regression checks will cover clean startup, tour order, profile ownership, and checkpoint precedence.
