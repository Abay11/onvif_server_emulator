# Tasks

## 1. SOAP timeout contract

- [x] 1.1 Parse the required `Timeout` in the Events dispatcher and use checked duration conversion. Add Boost.Test coverage for zero, fractional seconds, equivalent one-minute forms, negative and calendar values, malformed input, and overflow. Run the existing Replay duration tests if parsing is shared.
- [x] 1.2 Return a SOAP Sender fault for missing or invalid durations and the typed `PullMessagesFaultResponse` for a supported duration form above 60 seconds. Check both limit fields against the pinned Events WSDL, verify that a positive oversized `MessageLimit` alone succeeds, and verify that a valid pull after either fault can still consume queued events.

## 2. Wait behavior and settings

- [x] 2.1 Carry the validated timeout through the wait timer and pending lease on the Event worker. Add checks for immediate queued delivery, notification during a wait, a fractional empty timeout, zero-time polling, and consecutive pulls that preserve the subscription and unsent queue entries.
- [x] 2.2 Deprecate the saved timeout keys in the event schema, update the shipped example, describe request control in README and the Event and architecture docs, and show the actual maximum in administration status. Verify that both legacy and updated configuration copies validate and that a legacy fixed wait has no effect on a request.

## 3. Recording Control and integration checks

- [x] 3.1 Extend the dynamic recording smoke test with the A.62 polling pattern. Use `PT20S` and `MessageLimit=1`, keep older notifications queued, and check Active, PartiallyActive, and Idle transitions for a job with one source. Validate the response and typed `Information` against the pinned ONVIF contract. Check the token, property operation, transition timestamp against the test window, and aggregate, source, and track state values. Also time an empty `PT20S` pull with a distinct legacy timeout configured.
- [x] 3.2 Build the local checkout in the documented WSL dev container, run CTest, and run `dynamic_recording_smoke.py`, `event_delivery_smoke.py`, and `network_smoke.py` against the source-built server using the documented disposable settings. Record the commands, results, and environment limits.

## Validation

The local Docker Engine in mirrored WSL2 ran the `osrv-dev:latest` development
image with the checkout mounted at `/workspace` and the June 2026 contract
cache mounted at `/contract`.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 unit_tests/dynamic_recording_smoke.py --binary build/main --contract /contract
python3 unit_tests/network_smoke.py --host "$interface" --advertised-ip "$interface" --multicast-interface "$interface"
python3 unit_tests/event_delivery_smoke.py --host "$interface"
python3 scripts/validate_configs.py
python3 scripts/validate_configs.py "$legacy_config"
```

The build, CTest and all three smoke tests passed. The dynamic recording smoke
test validated both fault detail fields and the A.62 JobState payloads against
the pinned schemas. Its empty `PT20S` pull took 20.00 seconds with a legacy
22-second wait configured. The shipped and legacy configuration copies passed
validation, and administration status reported a 60-second maximum for both.

Event and network smoke testing used disposable configurations with SOAP
authentication disabled. The network checks used the isolated Docker bridge
interface for advertised addresses, multicast discovery, and RTP/TCP and
RTP/UDP. Windows/VMS and LAN acceptance were outside this run. The optional
link-local IPv6 ingest scenario was skipped.
