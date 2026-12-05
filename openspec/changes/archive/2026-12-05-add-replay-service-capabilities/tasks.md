# Tasks

## 1. Replay SOAP operation

- [x] 1.1 Register the Replay `GetServiceCapabilities` handler as `PRE_AUTH` and serialize the Replay capabilities with the existing SOAP and HTTP helpers. Add Boost.Test coverage at the configured Replay route for the supplied default-namespace request, an equivalent prefixed request, and the Sender faults for wrong namespaces and unexpected arguments. Verify HTTP status, response namespaces, and attribute values.
- [x] 1.2 Add the unauthenticated Replay request to `unit_tests/authentication_smoke.py`. Verify it returns the expected capabilities without a challenge in Digest, WS-Security and combined modes.
- [x] 1.3 Add the Replay capability query to `unit_tests/recording_storage_smoke.py`. Validate the request and response against the Replay WSDL schema in the pinned ONVIF 26.06 bundle and check the binding action. Verify the values on an empty archive and retain the existing interleaved RTP replay check.

## 2. Device service listing

- [x] 2.1 Reuse the Replay serializer in Device `GetServices`. Extend the recording storage contract checks to verify the advertised XAddr over HTTP and HTTPS, the Replay element inside the Device wrapper for `true` and `1`, omission of the wrapper for `false` and `0`, and omission of the entry when Replay is disabled.
- [x] 2.2 Document the Replay capability query, current advertised transports and default timeout behavior in the recording section of `docs/NVR_CHANNELS.md`. Check the example and protocol references against the response and pinned contract.

## 3. Integration validation

- [x] 3.1 Build the affected targets with the documented WSL Docker development workflow and run `ctest --test-dir build --output-on-failure`. Run the recording storage and authentication smoke scripts with disposable configuration, and run `python3 unit_tests/network_smoke.py` against the test server using the documented interface and authentication settings. Record the commands run and any validation limits.

### Validation results

The following commands passed in the documented `osrv-dev:latest` image
on the local WSL Docker Engine.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /contract
python3 unit_tests/authentication_smoke.py --binary build/main
python3 -u unit_tests/network_smoke.py --host 172.17.0.2 --advertised-ip 172.17.0.2 --multicast-interface 172.17.0.2
```

The recording and authentication scripts used disposable configuration and
loopback endpoints. The recording smoke and documentation example checks used
the pinned ONVIF 26.06 contract. The network smoke used a disposable
configuration with authentication disabled and the container's bridge IPv4.
It passed unicast and multicast discovery and RTP over TCP and UDP within
that network namespace. Windows/VMS and external LAN reachability were outside
the validation scope.
