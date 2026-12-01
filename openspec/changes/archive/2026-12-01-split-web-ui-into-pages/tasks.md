# Tasks

## 1. Embedded pages and navigation

- [x] 1.1 Extract the shared shell and nine section fragments, register the exact paths in `web/AdminUi.cpp`, and update `CMakeLists.txt` and `web/Assets.h.in` to embed and track the inputs. Extend `unit_tests/admin_ui_tests.cpp` to verify the expected section, title, active sidebar link and HTML headers for each authenticated route, plus the `/admin` entry point.
- [x] 1.2 Handle known legacy fragments and preserve the requested section through sign-in and session expiry. Extend the HTTP and browser checks to verify administrator session enforcement on all pages, an authenticated and signed-out legacy bookmark, direct sign-in return, invalid destination fallback, and the existing API 401 and sign-out behavior.
- [x] 1.3 Document the canonical paths and bookmark behavior in `docs/WEB_UI.md` and update links in `README.md`, `docs/CONFIGURATION_UI.md` and `docs/DETECTORS_UI.md`. Verify the documented paths against the route table.

## 2. Section controls and lifecycle

- [x] 2.1 Adapt shared status, notices and rendering so each page updates its own elements. Exercise Overview, the Configuration tables, active network settings and active authentication scheme in Chromium, and verify the shared connection indicator and sign-out control on each page.
- [x] 2.2 Scope configuration, channel, network, users and detector editors to their pages, preserving the validation dialogs, restart-required feedback and dirty-state checks. Add navigation coverage for leave cancellation, confirmed discard and a clean transition after saving. Update `configuration_ui_browser.py`, `config_validation_browser.py` and `detector_controls_browser.py` to use canonical paths and run them against copied configuration.
- [x] 2.3 Initialize Recording Storage on entry, keep journal and detector polling on their pages, and scope restart confirmation and reconnect handling to System. Check recording controls on direct entry, inspect browser requests after leaving the journal and detector pages, and verify restart confirmation and reauthentication. Update `docs/architecture.md` and `docs/WEB_UI.md` to describe the embedded layout and polling behavior.

## 3. Integration checks

- [x] 3.1 Build the affected targets in the development environment documented in `BUILD.md` and run CTest, `admin_ui_smoke.py` and the administration browser checks. Verify all sidebar transitions, direct loads, reload, Back/Forward and keyboard navigation at desktop and narrow widths, and check a protected deep link on HTTPS.
- [x] 3.2 Run the repository network smoke check against the source-built server with copied, smoke-compatible configuration in the documented network environment. Record the commands run and any environment-dependent limits.

## Validation

- Built in the documented `osrv-dev:latest` image with
  `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`
  and `cmake --build build --parallel 2`. Passed
  `ctest --test-dir build --output-on-failure`.
- Ran `python3 unit_tests/web_login_browser.py`,
  `python3 unit_tests/configuration_ui_browser.py`,
  `python3 unit_tests/config_validation_browser.py`,
  `python3 unit_tests/detector_controls_browser.py`, and
  `python3 unit_tests/https_smoke.py --browser` in the Chromium development
  container. All passed against temporary configuration copies.
- Ran `python3 unit_tests/admin_ui_smoke.py --network-smoke` in an isolated
  development container. It ran `python3 unit_tests/network_smoke.py` against
  the source-built emulator with copied configuration and SOAP authentication
  disabled. Unicast and multicast WS-Discovery plus TCP and UDP media passed.
- Verified WSL mirrored mode with `wslinfo --networking-mode`. In the
  host-network development container, ran
  `python3 unit_tests/network_smoke.py --host 127.0.0.1 --advertised-ip 127.0.0.1 --multicast-interface <interface-ipv4>`
  with `127.0.0.1` and the mirrored default-route interface as the multicast
  interface. Both runs passed the HTTP checks and timed out waiting for the
  unicast discovery reply. Windows and VMS client interoperability remains
  unverified.
