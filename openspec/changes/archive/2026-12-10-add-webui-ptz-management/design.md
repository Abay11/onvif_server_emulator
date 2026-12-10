# Design

## Context

The PTZ controller added in `58a44d2` owns node motion, preset recall, accessory modes, and the tour scheduler. It persists definitions and position to `ptz_state.json`. The current snapshot exposes a preset token for both an active recall and a reached preset, and an active tour token and phase without the owning profile or current spot. Preset lifecycle events already distinguish `Invoked`, `Reached`, and `Aborted`. See [the proposal](proposal.md) and [the current PTZ implementation guide](../../../docs/PTZ.md).

## Goals / Non-Goals

**Goals**

Share the live profile catalog, controller, persistence, and validation across the two entry points. Adopt the embedded admin shell, authentication, and same-origin policy.

**Non-Goals**

Manual movement controls, home configuration, PTZ topology editing, video reframing, and OSD are outside this page. Presets capture the current stationary coordinates. Positions can be reached through ONVIF movement or an existing preset before capture.

## Decisions

### Resolve the current channel and profile on the server

Use the active `ChannelTopology` and the live `MediaProfilesManager` catalog. List each channel, including channels without a usable PTZ profile. In legacy catalog mode, derive the channel grouping from the active video source and the compatible PTZ associations. Use stable tokens and the topology or catalog labels for display.

Extract a transport-independent route resolver from the compatibility and normalization logic in `ptz_service.cpp` and `UpdateRoutes`. Each selected read or write checks that the supplied channel and profile still resolve to the requested association. Acquire the media catalog lock before accessing the controller, following the existing lock order. Use the profile's default speed and effective limits for recall and the existing model's capabilities and limits for form options. The page shows shared node state even if the active tour belongs to a different profile.

An internal SOAP call was considered. Direct invocation of the shared controller fits the browser session model and exposes details such as recall outcome and tour dwell through one in-process read.

### Use the existing WebUI route and mutation conventions

Add `/admin/ptz` to the canonical page table and embed the page fragment and script through CMake. Use the existing session guard, sign-in return mapping and response headers. A `GET /admin/api/ptz` request returns the catalog or the selected channel and profile's view. A `POST /admin/api/ptz` request specifies the action, target selectors, any edited definition, and the applicable expected version. Require the existing same-origin marker with the PTZ action and a size-bounded JSON object. Return structured field, target, conflict, and save errors so the page can retain drafts and explain failures. Preserve existing SOAP authorization and fault mapping.

### Commit definitions once and guard edits against concurrent changes

Use the controller's existing validations and persistence-before-success path for preset and tour definitions. For WebUI tour creation, validate and persist the full draft in one controller operation before emitting the initialization event. Factor this through the same save rules as existing tour mutations, including capacity and single auto-start handling. The SOAP `CreatePresetTour` entry point retains its empty-tour transaction. A browser composition of SOAP Create and Modify was considered. Separate commits would expose the empty tour if the second operation failed.

Include an opaque version based on the saved definition for preset updates and deletes and tour updates and deletes. Compare the expected version with the committed definition inside the same controller critical section as the mutation. Runtime progression does not affect definition versions. A concurrent change through SOAP that leaves the saved definition different produces a conflict on the WebUI. Use the same error handling for dependencies that disappear before a save. Continue reflecting existing controller behavior for active tours and auto-start changes and return the committed result.

### Display controller state and command acknowledgements

Extend the controller snapshot under its mutex with the latest preset recall identity, sequence and phase, plus active tour owner and spot. Update recall outcome at the existing lifecycle transitions, retaining the latest terminal result in memory when the preset ceases to be current. This covers completion between polls and activity initiated by either entry point. Include a distinct indication of a running washing procedure from controller state, alongside the last accepted command and actual accessory modes. Keep these observation fields transient. A WebUI event subscription was considered. Sampling the snapshot avoids a separate browser subscription and provides state immediately on entry.

Use bounded polling while the selected PTZ view is open. Start with a cadence of approximately 500 ms to observe the bundled washer's one-second phase under normal local conditions. Discard responses for superseded selections, stop polling on page exit, and label stale samples on refresh failure. Update live status separately from editor fields. Treat “filling tour” as editing a draft and “processing tour” as live travel or dwell. Show an acknowledgement for the request and a separate state for the subsequent operation. Protect drafts on sidebar navigation and channel or profile changes.

### Protocol references

Preserve the SOAP operations, serializers, and schemas. The relevant contract is ONVIF PTZ 26.06 §§5.3–5.8 and §5.11, with the reserved auxiliary command catalog in Core 26.06 §8.7. The WebUI presentation of recall and travel or dwell phases uses the emulator controller's internal state. [PTZ 26.06](https://www.onvif.org/specs/2606/ONVIF-PTZ-Service-Spec-v2606.pdf), [Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf), [pinned PTZ WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver20/ptz/wsdl/ptz.wsdl), [pinned shared XSD](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd).

## Risks / Trade-offs

- Multiple profiles can address the same node. Show the owning profile of the running tour and resolve each write by the explicit selected profile and channel.
- Polls can miss short intermediate phases. Keep the latest recall outcome and report accessory modes as of each sample. Command acknowledgements remain visible independently of those samples.
- Saving or operating a tour can change auto-start on this or another tour. Refresh committed definitions after a successful operation and surface conflicts if those definitions changed while a draft was open.

## Migration Plan

Deploy the updated executable with the current configuration directory. Existing definitions retain their tokens and are loaded from the same state file. Rolling back the executable leaves definitions readable by the previous controller.
