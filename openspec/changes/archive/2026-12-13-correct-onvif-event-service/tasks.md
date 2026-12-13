# Tasks

## 1. Event capability discovery and PullPoint capacity

- [x] 1.1 Resolve Event SOAP envelope, operation and addressing by expanded QName, and register `GetServiceCapabilities` as `PRE_AUTH`. Add HTTP checks for the WSDL response action, namespace, content type, requests under default or alternate prefixes, and rejection of the same local name in the wrong namespace.
- [x] 1.2 Reuse the Events capability serializer in Device `GetServices`. Verify equality with `IncludeCapability=true`, absence with `false`, the legacy Event capability shape and the correct advertised HTTP/HTTPS XAddr. Exercise EVENT-5-1-1 and EVENT-5-1-2.
- [x] 1.3 Enforce the documented 32 active PullPoints in the worker and return the typed creation fault when full. Test the final available slot, the first refused request, unique usable endpoints and slot reuse after unsubscribe or expiry. Exercise EVENT-3-1-37 using the limit from discovery. Document the capacity in `docs/EVENT_DELIVERY.md`.

## 2. Subscription deadlines and SOAP faults

- [x] 2.1 Read `InitialTerminationTime` from creation and `wsnt:TerminationTime` from Renew. Validate relative durations, absolute UTC, omission where allowed, past values, malformed inputs and out-of-range values. Test that the reported UTC deadline is the effective idle expiry, that failed renewal preserves the previous deadline, and that accepted renewal reschedules it. Exercise EVENT-3-1-20 and the prior passing creation and renewal scenarios.
- [x] 2.2 Align typed WS-BaseNotification faults across the Event and subscription routes. Verify SOAP content type, Receiver code, fault action and schema-valid detail for repeated unsubscribe, unknown references and closing a pending pull. Exercise EVENT-3-1-19. Check that the ONVIF-specific PullMessages limit fault still returns the WSDL action and limit details.
- [x] 2.3 Verify that an active long poll completes even when the previous deadline would expire during the request, and that valid polls preserve later explicit deadlines. Test keep-alive, timeout, immediate polls and independent expiry using controlled clocks where practical. Update `docs/EVENT_DELIVERY.md` with the supported timing and default lease.

## 3. Topic and content filtering

- [x] 3.1 Compare the generated and shipped file-backed topic catalogs with enabled topic registrations and custom topic snapshots. Add deterministic delivery checks populated from discovered topics for exact selection, two alternatives, subtree, subtree-plus-OR and property synchronization. Verify excluded traffic does not consume MessageLimit and that an empty expression and bare `|` still fault. Exercise EVENT-3-1-16 and EVENT-3-1-25 and EVENT-3-1-33 through EVENT-3-1-35.
- [x] 3.2 Implement Core §9.4.4 ItemFilter evaluation before enqueue. Use Boost.Test to cover Source, Key and Data semantics, `SimpleItem` value matching, `ElementItem` presence, same-item attribute tests, namespaces, boolean precedence and matching and nonmatching events.
- [x] 3.3 Integrate ItemFilter with topic selection for initial state, live events and synchronization. Advertise the URI in generated and file-backed responses. Verify EVENT-1-1-2, revise the negative assertion from EVENT-3-1-17 to check the applicable typed fault, and strengthen EVENT-3-1-38 with actual delivery checks. Document filters and their delivery scope in `docs/EVENT_DELIVERY.md`.

## 4. Opt-in Basic Notification and namespace scenarios

- [x] 4.1 Add disabled-by-default configuration, validate enabled callback origins and publish the producer capability from the same config. Test default config loading, malformed or disallowed consumer URIs, a SOAP fault while disabled and matching capability values. Document the callback configuration in `docs/EVENT_DELIVERY.md`.
- [x] 4.2 Implement `Subscribe`, `Notify` delivery and subscription management with the shared filter and lifetime behavior. Add the supported `GetCurrentMessage` fault. With a local callback listener, verify schema-valid notifications, filtered initial and live delivery, synchronization, renewal, expiry and unsubscribe. Check queue isolation and clean shutdown with an unavailable or stalled callback.
- [x] 4.3 Exercise EVENT-4-1-6 through EVENT-4-1-10 using a valid, reachable consumer address. Check default declarations on individual elements and ancestors, arbitrary and multiple prefixes for one URI, and local prefix rebinding. Include a wrong-QName negative case and the malformed IPv6 address form captured in the report.

## 5. End-to-end validation

- [x] 5.1 Build the local source with unit tests in the WSL development container from `BUILD.md`. Run `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON`, `cmake --build build --parallel 2` and `ctest --test-dir build --output-on-failure`. Validate representative Events responses and typed faults against the pinned schemas with `unit_tests/validate_event_xml.py` and the documented offline cache.
- [x] 5.2 With copied configurations, run `python3 unit_tests/network_smoke.py` and `python3 unit_tests/event_delivery_smoke.py` against the source-built emulator. Exercise HTTP, HTTPS, the separate PullPoint listener, and enabled and disabled callback delivery as applicable. Record results for all 16 failed scenario IDs, retain coverage for the 9 passing cases, and record any Windows/WSL reachability limits separately.

## Validation record

- Independent SOAP scenarios exercised all 16 failures listed in the design
  and covered the behavior from the 9 passing cases. Discovery, RTSP and
  independent PullPoint smoke checks passed against the source-built emulator.
- HTTP and HTTPS, the separate HTTPS PullPoint listener, disabled and enabled
  callback delivery, IPv6 loopback callbacks, and process shutdown passed in
  the isolated Linux container. External Windows and VMS reachability remain
  outside the validation environment.
- The source built in the documented `osrv-dev` container using CMake with
  unit tests enabled. CTest passed, and the offline ONVIF 26.06 validator
  accepted all 16 wire XML samples and four CTest XML fixtures. The pinned
  Device WSDL produced a type-table warning for its `tds:Capabilities`
  declarations without failing XML validation.
- The custom detector smoke test passed as an unprivileged user in both
  event-property response modes, including metadata routing and restart.
