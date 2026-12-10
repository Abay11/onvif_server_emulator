# Tasks

## 1. Bundled PTZ definitions

- [x] 1.1 Add the optional `InitialState` schema and the five presets and one profile-owned tour to `server_configs/ptz.config`. Run the configuration validator and add schema coverage for optionality and malformed initial definitions.
- [x] 1.2 Document the initial preset positions, main-stream tour, manual start, and checkpoint precedence in `docs/PTZ.md`. Check the example tokens and values against the bundled configuration.

## 2. Controller startup and persistence

- [x] 2.1 Load and validate the configured definitions on startup when the checkpoint is absent. Add controller coverage for five presets and one valid tour on the intended node, an incompatible configuration, and a configuration with no initial definitions.
- [x] 2.2 Verify through controller tests that existing checkpoints take precedence, including an empty checkpoint, and that saving edits and deleting definitions before restart preserves the resulting state and preset tokens.
- [x] 2.3 Update tests that depend on empty initial lists to use disposable configuration copies with initial definitions disabled. Run the existing controller and administration suites through CTest.

## 3. Startup integration

- [x] 3.1 Extend `unit_tests/ptz_smoke.py` to start from a pristine copy of the bundled configuration. Check WebUI and SOAP readback for both profiles, validate representative preset and tour SOAP responses with the pinned contract, and verify preset recall, all five tour visits, and return to idle.
- [x] 3.2 Build with unit tests enabled and run CTest and the PTZ smoke suite in the development environment documented in `BUILD.md` and `docs/PTZ.md`. Use disposable configurations and confirm that the shipped definitions remain in the packaged `ptz.config`.
