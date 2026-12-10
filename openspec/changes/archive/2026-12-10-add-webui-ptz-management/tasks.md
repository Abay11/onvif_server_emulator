# Tasks

## 1. Shared PTZ routing and controller

- [x] 1.1 Share the active profile resolver between SOAP, WebUI and controller routes. Verify node ownership and profile eligibility for two channels, same-node profiles, legacy catalog mode, and a detached PTZ configuration.
- [x] 1.2 Extend the controller snapshot with preset recall identity and lifecycle outcome, active tour owner and spot, and timed auxiliary activity. Extend `ptz_tests.cpp` with clock-driven checks for immediate recall, arrival and interruption between reads, tour travel and dwell, and washer and wiper transitions.
- [x] 1.3 Add transactional creation of a complete tour and guarded preset and tour edits through the shared controller. Test valid creation, stale definitions, invalid targets, capacity, save rollback, auto-start interactions and stable tokens. Verify SOAP empty-tour creation and operation behavior through the existing regression checks.
- [x] 1.4 Update `docs/PTZ.md` and `docs/architecture.md` with the shared state and persistence boundaries, and check the pinned PTZ 26.06 references and implementation details against the code.

## 2. Administrator page and API

- [x] 2.1 Register and embed `/admin/ptz` with the canonical page table, current-page marker and sign-in return. Extend WebUI navigation checks for a direct PTZ link and for loading PTZ assets on that page.
- [x] 2.2 Implement guarded catalog, status and command requests using the selected channel and profile. Extend admin HTTP checks for missing sessions, same-origin enforcement, invalid JSON, unavailable or mismatched selectors, conflicts and durable write errors.
- [x] 2.3 Build the channel and profile selectors, preset actions, and ordered tour editor with target, speed, dwell, direction, recurrence and auto-start fields. Verify capture and update at rest, preset reference errors, all supported spot types, tour ordering, and preservation of drafts on rejected writes or cancelled navigation.
- [x] 2.4 Add live motion, recall, tour and accessory panels and action feedback. Verify Start, Pause, Resume, and Stop, external motion, a tour running through another profile, washing procedure transitions, stale status on failed refresh, and polling cleanup on selection change or page exit.
- [x] 2.5 Document the route, selectors, preset capture workflow, tour draft and execution states, auxiliary simulation, error responses and verification procedure in `docs/WEB_UI.md`. Check the examples against the implemented page and API.

## 3. Integrated validation

- [x] 3.1 With a source-built server and disposable configs, exercise the WebUI and SOAP against two channels and multiple profiles on one node. Verify that each entry point sees saved changes from the other, unrelated channels remain independent, transient activity resets at restart, and saved positions, presets and tours reload under the same ownership.
- [x] 3.2 Use the documented WSL Docker `dev` workflow to configure a Debug build with `ENABLE_UNIT_TESTS=ON`, run `cmake --build build --parallel 2` and `ctest --test-dir build --output-on-failure`, then run `python3 unit_tests/admin_ui_smoke.py --network-smoke` and the pinned-contract `unit_tests/ptz_smoke.py` workflow in `docs/PTZ.md`. Report the actual commands and validation limits.
