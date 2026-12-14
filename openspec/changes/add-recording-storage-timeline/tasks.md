# Tasks

## 1. Channel and calendar browsing

- [x] 1.1 Add the archive panel to `web/pages/recordings.html` and integrate it with the channel and job snapshot in `web/configuration.js`. Replace the row's expanded span list with its interval count or empty summary. Verify that changing the viewed channel preserves fill checkboxes and that channels with a saved job and an unavailable source remain browsable.
- [x] 1.2 Implement precise UTC span parsing, month navigation, coverage markers, day selection, and latest-footage navigation. Add Chromium checks in `unit_tests/recording_storage_browser.py` for empty and historical archives, channel switching, multi-day coverage, and a span ending exactly at local midnight.
- [x] 1.3 Document the per-channel coverage panel, calendar controls, and snapshot source in `docs/WEB_UI.md`. Verify the labels and entry route against the embedded page.

## 2. Timeline and interval details

- [x] 2.1 Render the responsive day and hour timeline using clipped spans with proportional positions and blank gaps. Verify in Chromium that known synthetic spans and gaps match their positions on the rendered axis, and that dates on both daylight-saving transitions have the expected elapsed scale and distinguishable repeated times. Set the test browser's time zone explicitly.
- [x] 2.2 Provide accessible date controls, a coverage legend, and paged interval details with exact clipped times. Verify keyboard operation, narrow and wide layouts, and bounded DOM size with a dense fixture. Update the operator walkthrough in `docs/NVR_CHANNELS.md` to describe the local time axis, hour view, and text details.

## 3. Snapshot updates and existing recording actions

- [x] 3.1 Apply refreshed coverage to the open view after Refresh and successful Start, Stop, Fill, and Clear. Prevent stale response races and distinguish an unsuccessful refresh from an empty successful result. Extend the Chromium test to verify retained channel/date, coverage changes in place, an Active gap, and refresh error recovery.
- [x] 3.2 Keep existing Chromium assertions for fill validation, subset and all-channel fill, reload, and confirmed or cancelled clear. Verify that coverage browsing never alters the fill target, period, or template. Document when the coverage snapshot updates in `docs/WEB_UI.md`.

## 4. Integration verification

- [x] 4.1 Configure and build the embedded assets and application in the documented WSL Docker `dev` workflow. Run `ctest --test-dir build --output-on-failure` and `python3 unit_tests/recording_storage_browser.py --binary build/main` in the documented Chromium/Selenium environment against the resulting binary. Use the script's disposable configuration and record the commands and results.

### Validation results

The WSL Docker Engine ran the configure, build, and CTest commands in
`osrv-dev:latest` with the documented build and ccache volumes. CTest passed
its single target, which runs the Boost.Test suite.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

The browser suite passed in `osrv-osd-webui-validation:local` against the
same build volume, using container loopback and the script's disposable
server configuration. Chromium used the `America/New_York` time zone.

```bash
python3 unit_tests/recording_storage_browser.py --binary build/main
```
