# Device I/O SOAP contract

The emulator implements the relay and Digital Input operations described in
DeviceIO 22.06 §§5.6–5.7 and 5.9–5.10 and Core 26.06 §8.6. It uses the wire
definitions from the pinned 26.06 bundle. The DeviceIO WSDL embeds schema
version 21.06, Device Management embeds 26.06, and their shared ONVIF types and
common schemas embed 25.12 and 25.06 respectively.
[DeviceIO specification](https://www.onvif.org/specs/2206/ONVIF-DeviceIo-Service-Spec-v2206.pdf)
[Core specification](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf)
[DeviceIO WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/deviceio.wsdl)
[Device Management WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/device/wsdl/devicemgmt.wsdl)
[ONVIF types XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd)
[Common XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/common.xsd)

The DeviceIO binding uses a lowercase `deviceio` in its SOAP action URIs.
`GetRelayOutputs` and `SetRelayOutputState` on that endpoint use Device
Management message elements. DeviceIO `SetRelayOutputSettings` accepts a
`RelayOutput` with its token attribute and `tt:Properties`. The Device
Management operation accepts `RelayOutputToken` followed by `Properties`
in the Device Management namespace. These forms follow the WSDL message
definitions where the specification's request summaries differ. Both
endpoints share relay tokens, settings and logical state.

The simulated relays support bistable and monostable modes, and either idle
polarity. Monostable delays range from 1 ms to 120 seconds and are rounded to
the nearest millisecond. Bistable settings ignore the delay value.

## Event delivery

| Topic | Source | `LogicalState` |
| --- | --- | --- |
| `tns1:Device/Trigger/DigitalInput` | `InputToken` | `xsd:boolean`, with `true` for a closed input circuit |
| `tns1:Device/Trigger/Relay` | `RelayToken` | `tt:RelayLogicalState`, with `active` or `inactive` |

Both topics use the ONVIF topic namespace `http://www.onvif.org/ver10/topics`.
PullPoint subscriptions receive the current state at creation and at
`SetSynchronizationPoint`. Subsequent messages report effective logical
transitions. Changing idle polarity can change wired inputs without changing
the relay's logical state.

Legacy `DigitalInputsAlarm.Topic` overrides are superseded by the standard
Digital Input topic. Update PullPoint filters and Media and Media2 metadata
filters accordingly. The legacy automatic settings still seed the device I/O
configuration until the first save.

For RTSP event metadata, enable Events on the profile's MetadataConfiguration
and select one or both topics in its EventSubscription filter. Use the
ConcreteSet expression `tns1:Device/Trigger//.` to receive both properties.
Attach the metadata configuration to the profile through Media or Media2,
then open its RTSP URI. Each matching stream receives current device I/O
properties at playback and subsequent transitions regardless of channel.

## Administration

Open **Input / Output** at `/admin/io`. The page shows the running count beside
each saved count. Save new counts and restart from **System** to activate them.
Virtual links, relay settings and simulation settings take effect when saved.
For each running relay, choose **Bistable** or **Monostable** and its normally
open or normally closed idle contact. Monostable delays range from 1 to 120000
milliseconds.

Use **Activate** or **Deactivate** to switch the relay immediately using its
saved settings. Activation reverses the idle contact. A bistable relay holds
until deactivation. A monostable relay returns to its idle contact when the
delay expires. Activating it again restarts the delay, and deactivation cancels
the delay and restores the idle contact immediately. The page shows both the
physical contact and the logical state. These commands and timer expiry
publish relay and linked-input property changes to matching ONVIF subscribers.

Select each Digital Input that a relay should drive. Any closed linked
contact activates the input and the input releases when all its contacts
open. Automatic toggling applies to unwired inputs. **Run once** applies a
two-second pulse to an inactive input. An input stays active at pulse expiry
while a linked contact is still closed.

## Validation

Use the repository's Docker development target with unit tests enabled. The
workflow smoke test uses a temporary multi-channel configuration and can also
run the unicast, multicast discovery, and TCP/UDP RTSP network checks.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 unit_tests/config_schema_tests.py
python3 unit_tests/device_io_smoke.py --binary build/main --contract /path/to/contract --mixed-video --browser --network
python3 unit_tests/web_login_browser.py --binary build/main
```

The decoded video check uses GStreamer Python bindings and Tesseract. Use
`--browser` with the workflow test in the Chromium/Selenium environment to
edit video inputs and relay settings, observe the contact and input indicators,
and verify bistable hold, monostable expiry, reactivation and explicit
deactivation. The workflow checks relay and wired-input notifications and
duplicate suppression through PullPoint and Media/Media2 RTSP metadata. The
mixed-source test keeps the synthetic and file-backed streams open on the same
device while exercising both SOAP endpoints.

The Docker fixture uses the loopback interface for local unicast and multicast
discovery and for RTSP/RTP over TCP and UDP. Windows firewall and external VMS
coverage require the deployment checks in [WSL2 networking](WSL2.md).
