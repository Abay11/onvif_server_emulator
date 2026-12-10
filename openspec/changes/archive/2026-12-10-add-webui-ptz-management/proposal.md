# Proposal

## Why

The emulator now runs and persists PTZ operations through ONVIF. Administrators need a dedicated WebUI page to configure presets and tours, exercise auxiliary commands, and observe their effects on a selected channel.

## What Changes

- Add a PTZ page to the administration sidebar with channel and compatible media profile selection.
- List, capture, update, recall, and remove node presets. Create, edit, reorder, and remove profile-owned tours, and provide Start, Pause, Resume, and Stop controls.
- Show live coordinates and movement, preset recall progress and outcome, the active tour and its travel, dwell, or pause phase, and unsaved tour edits.
- Invoke the selected node's advertised auxiliary commands and display request results and simulated accessory activity, including completion of a timed washing procedure.
- Apply saved definitions through the shared PTZ controller and state file so changes are available immediately to ONVIF clients and survive restart.

## Capabilities

### New Capabilities

- `web-ui-ptz-management` covers channel-scoped PTZ administration and monitoring.

### Modified Capabilities

- `web-ui-navigation` covers the new canonical PTZ route and navigation with unsaved PTZ edits.

## Impact

The embedded page and assets, administrator JSON API, shared PTZ routing and controller snapshots, and PTZ and WebUI regression checks are affected. The public ONVIF contract and PTZ state file format are preserved.
