# Tasks

## 1. PTZ inventory and configuration

- [x] 1.1 Normalize PTZ node and configuration validation across `ptz.config`, the channel catalog and the legacy fallback. Add bundled generic pan/tilt and zoom spaces, defaults, speed and limits, and validate ranges and references in the loader and configuration schemas. Verify bundled, legacy and two-channel fixtures, and document supported configuration values.
- [x] 1.2 Update the shared configuration writer, node and option handlers, `SetConfiguration`, compatibility queries, and Device/PTZ capability serialization. Check WSDL/XSD element order, repeatable spaces, exact default-space fields, live and saved values, use counts, selector faults and consistency between Device and PTZ.

## 2. Controller and movement

- [x] 2.1 Add a server-owned, node-scoped controller, synchronized read-only snapshots and scheduler lifecycle. Register C++ source and Boost.Test files in the corresponding CMake targets. Use an injected clock to verify node isolation, snapshot coherence, stale timer cancellation and shutdown.
- [x] 2.2 Implement absolute, relative, continuous and selective stop kinematics and connect `AbsoluteMove`, `RelativeMove`, `ContinuousMove`, `Stop` and `GetStatus`. Check intermediate positions, coordinate and speed space selection, omitted groups, zero velocity, all Stop flag combinations, boundary behavior, explicit/default timeout, interruption and role checks. Verify representative SOAP request/response and fault shapes and document the movement model.
- [x] 2.3 Implement atomically saved PTZ state and position checkpointing. Verify restart recovery, clean shutdown during motion, rejected or failed writes, and retired or incompatible identities with isolated configuration copies. Document the checkpoint lifetime and restart behavior.

## 3. Media and Media2 parity

- [x] 3.1 Complete PTZ profile discovery and association using the shared catalog. Verify Media profile queries and PTZ add/remove, Media2 profile queries and generic PTZ add/remove, PTZ-compatible configuration retrieval, custom profiles, profile deletion, and applicable same-channel and fixed-profile restrictions. Confirm one endpoint's update reads back through the other.
- [x] 3.2 Drive actual PTZ changes using profiles found or created via either Media endpoint. Check common state for two profiles of one node, independent state across nodes, and faults for a missing profile, detached configuration or cross-channel attachment.

## 4. Presets, home and tours

- [x] 4.1 Add preset CRUD/recall and home set/recall, including both fixed and writable nodes. Verify stable tokens, current or saved coordinates, recall while another action is underway, moving-state restrictions, capacities, missing tokens and the fixed-home fault. Document the capabilities and validate representative SOAP messages.
- [x] 4.2 Implement tour create, get, list, options, modify and remove, including profile ownership, node capacity, token resolution and all three supported spot forms. Verify empty and populated tours, duplicate or invalid parameters, foreign tokens, rejected writes and saved definition round trips. Validate representative tour XML.
- [x] 4.3 Implement `OperatePresetTour` and the tour scheduler. Verify Start, restart, Pause, resume via Start, Stop, both directions, dwell, earliest recurrence limit, conflict faults, auto-start uniqueness and restart behavior. Verify removal, detachment and manual movement resolve active tour state without stale callbacks. Document behavior and the advertised tour options.

## 5. Auxiliary activity and Event delivery

- [x] 5.1 Implement per-node auxiliary capability serialization, input matching and simulated effects for the Core commands and the configurable emulator accessory pairs. Check every advertised command, ongoing motion during an auxiliary action, completion and cancellation of a washing cycle, unsupported input faults, response shape and the documented command catalog.
- [x] 5.2 Connect transitions to `EventSource` and advertise matching TopicSet descriptions for configured and generated `GetEventProperties` responses. Verify preset Invoked/Reached/Aborted/Left ordering, tour Initialized/Changed/Deleted properties and structured payloads, and movement and auxiliary extension notifications through filtered PullPoint subscriptions. Cover synchronization during updates and ensure failed mutations emit no transition events. Document both standard and emulator topics and their fields.

## 6. Integration verification

- [x] 6.1 Use the documented WSL Docker `dev` workflow in BUILD.md. Configure with `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`, build with `cmake --build build --parallel 2` and run `ctest --test-dir build --output-on-failure`. Record the commands, Docker context and any validation limits.
- [x] 6.2 Run `python3 unit_tests/network_smoke.py` against a running emulator with a configuration copy and environment-appropriate addresses. Run the new PTZ SOAP/Event integration coverage with both Media endpoints, selected WSDL/XSD checks, restart, and at least two channels. Report separately any environmental discovery or UDP restrictions.
