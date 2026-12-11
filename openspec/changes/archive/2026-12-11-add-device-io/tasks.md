# Tasks

## 1. Device I/O model

- [x] 1.1 Add the shared controller and revisioned persistence. Migrate legacy input settings, preserve retained tokens and stage count changes until restart. Cover bootstrap, zero inventory, count changes, token retirement, concurrent saves and persistence failure in Boost.Test, and document the new configuration and restart behavior.
- [x] 1.2 Implement physical contact mapping, virtual links, legacy periodic simulation, Run once, and relay timers with deterministic clock coverage. Verify bistable and monostable behavior, normally closed polarity, multi-input fan-out, multiple relays per input, rewiring while closed, overlapping signals, timer cancellation and shutdown.
- [x] 1.3 Add and validate the bundled relay seed inventory with two normally open bistable outputs. Verify startup counts and stable tokens through the WebUI and SOAP. Cover legacy configurations without a relay seed, saved zero counts, and retirement without token reuse.

## 2. ONVIF SOAP and event delivery

- [x] 2.1 Check the DeviceIO and Device Management operation matrix against the pinned WSDLs, imported schemas and cited specifications, then wire inventory, settings, options, actuation and capability handlers to the controller. Extend device service SOAP tests for zero and nonzero counts, namespace, action, field order, access classes, shared settings, correct faults and no side effects on failure. Validate representative responses and faults against resolved schemas where practical and record the precise contract references.
- [x] 2.2 Route Digital Input and Relay properties through EventSource, replace the legacy input generator's independent state, and merge sibling topics in GetEventProperties. Add Event and PullPoint checks for topic descriptions, initialization, multi-subscriber fan-out, filtered Changed delivery, duplicate suppression and SetSynchronizationPoint. Document the standard topics and custom-topic migration.
- [x] 2.3 Exercise event streaming with filtered metadata configured using both Media endpoints on different channels. Reuse the RTSP metadata bridge and fix any source scoping or serialization issue found. Verify matching and excluding filters, initialization and effective changes in decoded metadata, and document how to select the I/O topics.

## 3. Input / Output administration

- [x] 3.1 Register the authenticated Input / Output page, embedded assets, session return path and I/O administration routes. Move the Digital Input simulation controls out of Detectors. Add browser and API checks for direct links, session and origin guards, stale saves, draft preservation and section-specific refresh, and document the new page location.
- [x] 3.2 Implement count editing with active and pending values, per-relay input selection, live LEDs and contact graphics with state labels, and per-input Run once. Extend browser coverage for saving and reloading wiring, navigating with a draft, observing SOAP actuation without reload, and seeing a Run once pulse. Document restart activation, automatic simulation and the wiring behavior.
- [x] 3.3 Add per-relay mode, idle state and monostable delay editing and explicit Activate and Deactivate controls. Reuse the shared controller and revisioned persistence. Cover session and origin guards, stale saves, unknown tokens, validation, cross-interface settings readback, and settings persistence after restart.

## 4. Device I/O status in live OSD

- [x] 4.1 Add ordered typed port bindings to Plain OSDs through the existing catalog, Media2 extension and WebUI editor. Test cross-interface round-trip, standard Media2 style edits, invalid or retired tokens, and persistence. Document the extension and the editor's port picker.
- [x] 4.2 Render current device I/O snapshots before JPEG encoding, preserving live producer sharing for compatible overlays. Add per-channel synthetic and JPEG file or sequence modes through channels.config and the NVR Channels editor, with global defaults for older configurations. Verify that open synthetic and file-backed live streams on the same device reflect close and open transitions without reconnecting, and that unaffected sources and retired bindings render correctly.

## 5. End-to-end validation

- [x] 5.1 Build the local checkout with ENABLE_UNIT_TESTS in the documented WSL or Docker dev workflow and run the affected tests via CTest. Run network_smoke.py against the locally built server with a configuration copy and record the commands and network-specific limitations.
- [x] 5.2 Exercise the complete workflow on a multi-channel instance with a configuration copy. Save counts and restart, link a relay to two inputs, subscribe with PullPoint and Media metadata, open the I/O page and an OSD stream, actuate through both SOAP endpoints and verify state, notifications, and decoded video. Verify restart persistence and that channel changes do not create or remove device ports.
- [x] 5.3 Exercise bistable hold and monostable expiry, reactivation and explicit deactivation starting from WebUI commands. Verify the browser contact and input indicators, relay and linked-input notifications for matching PullPoint and Media or Media2 metadata subscribers, and duplicate suppression. Build the affected targets, run CTest, and record the browser and ONVIF checks.
