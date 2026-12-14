<h1 align="center">ONVIF Server Emulator</h1>

<p align="center">
  <strong>Test ONVIF clients and video management systems without physical cameras.</strong>
</p>

<p align="center">
  Emulate an IP camera or network video recorder (NVR) on Linux.<br>
  Test WS-Discovery, live RTSP video, synthetic analytics events, and recording search and replay.<br>
  Configure media profiles and detectors through the built-in administration WebUI.
</p>

<p align="center">
  <a href="docs/architecture.md"><img src="https://img.shields.io/badge/Documentation-2b6cb0" alt="Project documentation"></a>
  <a href="#run-a-locally-built-docker-image"><img src="https://img.shields.io/badge/Docker-Compose-2496ed?logo=docker&amp;logoColor=white" alt="Docker and Docker Compose deployment"></a>
  <a href="BUILD.md"><img src="https://img.shields.io/badge/C%2B%2B-20-00599c?logo=cplusplus&amp;logoColor=white" alt="C++20 build instructions"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0--only-6d3cab" alt="GPL-3.0-only license"></a>
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#webui-preview">WebUI preview</a> ·
  <a href="#what-you-can-test">Test scenarios</a> ·
  <a href="#linux-lan-access-and-discovery">LAN deployment</a> ·
  <a href="BUILD.md">Build from source</a> ·
  <a href="https://github.com/Abay11/onvif_server_emulator/releases">Releases</a>
</p>

## Quick start

Build from the checkout and bind the web and RTSP ports to your machine's
loopback interface. Live and replay video use baseline JPEG over RTP.

```bash
git submodule update --init --recursive
docker build -f docker/Dockerfile -t osrv-image:latest .
docker run --rm -d --init --name onvif-emulator \
  --mount type=bind,src=/etc/localtime,dst=/run/onvif-localtime,readonly \
  -e TZ=:/run/onvif-localtime \
  -p 127.0.0.1:8080:8080 -p 127.0.0.1:8443:8443 -p 127.0.0.1:8554:8554 \
  osrv-image:latest
```

| To try | Open or add |
| --- | --- |
| Administration WebUI | [http://127.0.0.1:8080/admin/](http://127.0.0.1:8080/admin/) |
| JPEG snapshot | [http://127.0.0.1:8080/snapshot.jpeg](http://127.0.0.1:8080/snapshot.jpeg) |
| ONVIF device in a client | `http://127.0.0.1:8080/onvif/device_service` |
| Live main stream in VLC | `rtsp://127.0.0.1:8554/Live&HighStream` with RTP over RTSP/TCP |

For the bundled local demo, sign in with administrator login `a` and password
`a1`. SOAP uses Digest or WS-Security by default. Change the example credentials
before exposing the server on a LAN.

```bash
vlc --rtsp-tcp 'rtsp://127.0.0.1:8554/Live&HighStream'
```

Use `docker logs onvif-emulator` to see startup output and
`docker stop onvif-emulator` to stop the demo. This setup supports manual client
connection over TCP. For multicast discovery and UDP media, follow
[Linux LAN deployment](#linux-lan-access-and-discovery) or the
[Windows/WSL2 networking guide](docs/WSL2.md).

## WebUI preview

[![Detectors page showing a Field Detector rule, its polygon over the simulated scene, and the administration sidebar](docs/images/webui-detectors.png)](docs/images/webui-detectors.png)

The **Detectors** page shows the region for a sample Field Detector rule. Drag
its vertices to change the region, or run the detector once to step the
simulation. [Administration WebUI guide](docs/WEB_UI.md)

## What you can test

| Workflow | How to try it |
| --- | --- |
| Discover and connect a device | Send an IPv4 WS-Discovery Probe on the LAN, then query Device, Media, or Media2 over HTTP/HTTPS. [Networking and endpoints](#network-endpoints-commonconfig) |
| Play a stream or send talkback audio | Open a live profile, choose TCP, UDP, or an HTTP/HTTPS tunnel, or send backchannel audio to a WAV capture. [Live delivery](docs/NVR_CHANNELS.md#live-delivery) · [RTSP tunnels](docs/RTSP_HTTP.md) · [Talkback](docs/RTSP_BACKCHANNEL.md) |
| Reproduce an analytics event | Configure a rule in **Detectors**, select **Run detector once**, and watch for notifications in the **Event journal** or a PullPoint client. [Detector controls](docs/DETECTORS_UI.md) · [Analytics rules and modules](docs/ANALYTICS.md) · [PullPoint](docs/EVENT_DELIVERY.md#pullpoint-behavior) |
| Consume metadata alongside video | Attach a metadata configuration to a profile to receive event notifications and, when configured, synthetic scene frames over RTSP. [Live metadata setup](docs/RTSP_METADATA.md) |
| Search an archive and replay a time range | Use **Recording Storage** to inspect footage, search the archive, and request a replay URI for an archived interval. [Recording and replay](docs/NVR_CHANNELS.md#recording) |

<p align="center">
  <img src="server_configs/rs/snapshot.jpeg" width="440" alt="Bundled synthetic snapshot showing a courtyard, lawn, and walkway">
  <br>
  <em><a href="server_configs/rs/README.md#neutral-snapshot">Bundled synthetic image</a> served by <code>/snapshot.jpeg</code>.</em>
</p>

Use a client that supports JPEG over RTP. Existing installations with older
video catalogs should follow the [offline upgrade guide](docs/NVR_CHANNELS.md#upgrade-saved-video-configuration).

The emulator implements a subset of ONVIF operations. Analytics use deterministic
synthetic inputs, and replay generates media for simulated recording intervals.
See the [architecture overview](docs/architecture.md) for implementation details
and limits.

## Run a Locally Built Docker Image

The project distributes source code. Build the image locally using the
[quick start](#quick-start) or [Docker Compose](#docker-compose).

### Linux: LAN access and discovery

On Linux, use the Docker host's LAN IPv4 in both environment variables.

```bash
docker run -d --init --network host \
  --mount type=bind,src=/etc/localtime,dst=/run/onvif-localtime,readonly \
  -e TZ=:/run/onvif-localtime \
  -e ONVIF_ADVERTISED_IPV4=192.168.1.10 \
  -e ONVIF_DISCOVERY_INTERFACE_IPV4=192.168.1.10 \
  --name onvif-emulator \
  osrv-image:latest
```

The discovery interface must exist on the Docker Engine host. Host networking
uses the host's ports directly; do not add `-p`. Default ports are TCP `8080`/`8443`
(HTTP/SOAP) and `8554` (RTSP), UDP `3702` (discovery), and UDP `50000–50199`
(RTP/RTCP). Allow the required traffic through the host firewall. A separate
PullPoint listener, if enabled in configuration, also needs its configured port.

Connect an ONVIF client to `http://192.168.1.10:8080/onvif/device_service` or use
automatic discovery. In VLC, test
`rtsp://192.168.1.10:8554/Live&HighStream` (quote the URL in a shell).
Check HTTP with `curl --fail http://192.168.1.10:8080/snapshot.jpeg -o snapshot.jpeg`.
The bundled configuration uses Digest / WS-Security SOAP authentication. WebUI sign-in uses
an enabled administrator account from `users.config`.

```bash
docker logs -f onvif-emulator
# Stop and remove the container when finished:
docker stop onvif-emulator
docker rm onvif-emulator
```

### Windows, macOS and local TCP testing

For Windows clients and LAN discovery, use **Docker Engine inside WSL2 mirrored
networking** and follow [the Windows/WSL2 guide](docs/WSL2.md), including firewall
setup. Docker Desktop's WSL integration is a different network topology.

For local TCP testing on Linux or Docker Desktop, use the [quick start](#quick-start).
On Apple Silicon, add `--platform linux/amd64` to run the image under emulation.
The validated LAN discovery and UDP media deployment uses Linux host networking
on native Linux or in the documented WSL2 setup.

### Docker Compose

From the repository root on Linux or inside the configured WSL2 distribution:

```bash
git submodule update --init --recursive
export ONVIF_ADVERTISED_IPV4=192.168.1.10
export ONVIF_DISCOVERY_INTERFACE_IPV4=192.168.1.10
docker compose up --build -d
docker compose logs -f
# Stop and remove the deployment:
docker compose down
```

Compose builds the image from the checkout and uses host networking. The
equivalent `docker run` deployment uses the same host ports.

Both Compose configurations use the Docker Engine host's `/etc/localtime`
for live and replay video timestamps. Set `TZ` before running Compose to
choose an explicit zone such as `Europe/Moscow`. The `docker run` examples
pass the host zone through a read-only mount. To use an explicit zone with
`docker run`, pass `-e TZ=Europe/Moscow` in place of the host time zone arguments.

### Administration WebUI

Open `https://<emulator-host>:8443/admin/` or `http://<emulator-host>:8080/admin/` (use the configured ports if different)
for application status, active settings, media profile associations, a live
system/detector journal with filters, detector/rule management with geometry
previews, editable media profiles and ONVIF configurations, a JSON configuration
editor, and application restart. The pages use the same listeners as ONVIF and
are bundled into the executable. Open `/admin/configuration` for the editor,
`/admin/detectors` for detector controls, or `/admin/system` to restart.
Sign in with any enabled `administrator` account from `users.config`, using the
same login and password as ONVIF. WebUI sign-in is mandatory even when SOAP
`authentication` is `none`. Sessions expire after eight hours and on application
restart; Sign out revokes the current session. Account passwords are excluded
from the status API. Rule edits persist to `channels.config`;
detector enable, auto generation and interval settings persist to event.config
and apply live. Rule engine and individual rule enable switches are runtime controls. See
[configuration administration](docs/CONFIGURATION_UI.md),
[detector administration](docs/DETECTORS_UI.md) and [WebUI documentation](docs/WEB_UI.md).

### Custom configuration and persistence

Use the complete `server_configs` directory from your checkout.

Edit the JSON `.config` files described below, then add this option **before the
image name** in the `docker run` command:

```bash
--mount "type=bind,src=$(pwd)/server_configs,dst=/app/server_configs"
```

For Compose, uncomment the `volumes` block in `compose.yaml`; its relative path
is resolved from the Compose file's directory. Mount the complete directory,
including `responses` and `rs`. After editing configuration, invoke ONVIF
[`SystemReboot`](docs/SYSTEM_REBOOT.md) to restart the application and reread the
files without restarting the container.
The environment variables in the examples override the corresponding IPv4 settings.

The application needs a writable configuration directory for initial archive
setup, recording changes, and persistent SOAP profile changes. For a read-only
mount with an empty archive, set `recording.initialize_archive` to `false`.
Without a mount, changes inside the container are lost when it is removed.
See [the file streaming example](docs/WSL2.md#5-addresses-configuration-and-files)
for an additional media mount.

### Updates and rollback

Back up the mounted configuration and keep the source revision used for the
current deployment. Check out the desired revision, update its submodules,
and rebuild with the same configuration. To roll back, rebuild the previous
revision and restore its matching configuration if needed.

## Building

See [BUILD.md](BUILD.md) for dependencies, Linux and Docker build instructions,
and testing procedures.

## Running the Server

Run the application from the repository root after building it:

```bash
./build/main ./server_configs
```

The optional first command-line argument specifies the configuration directory.
If omitted, the application uses `./server_configs`, relative to the current
working directory. A standard CMake build does not copy configuration files
beside the executable.

Linux is the supported build platform. On Windows, follow the
[WSL2 mirrored networking and firewall guide](docs/WSL2.md) for local VMS/VLC
clients and LAN access, including WS-Discovery.

## Configuration

Configuration files use JSON and have case-sensitive `lower_snake_case.config`
filenames (lowercase letters, with underscores between words and no spaces).
Shared settings are stored in `common.config`; service-specific settings are
stored in files such as `device.config` and `event.config`.

Existing configuration directories must use the same names: `device.config`,
`device_io.config`, `imaging.config`, `media.config`, `media2.config`, [`ptz.config`](docs/PTZ.md),
`recording_control.config`, `recording_search.config`, `receiver.config`, and `replay_control.config`. Rename older capitalized
filenames and replace spaces with underscores before running this version.

The server runs [JSON Schema validation](schemas/README.md) before persisting
configuration changes. WebUI save errors open a modal with the file, field path
and reason, keeping the draft for correction. The same checker can optionally
check manually edited files before startup. Schemas cover every bundled `.config`
file and can also be used by editors. The checker reports structural errors;
cross-file token references and topology consistency need separate validation.

Configuration support varies by operation. Some settings are hardcoded or only
partially implemented, so verify the relevant handler before relying on a
parameter to change server behavior. In particular, media settings returned by
SOAP operations do not necessarily change the RTSP pipelines.

### NVR channels (`channels.config`)

The explicit topology defines one to 32 channels, their source identities,
component inventory and media profiles. The bundled channel enables talkback on
both live profiles and saves WAV captures to `/tmp`.
Use **NVR Channels** in the administration UI to stage
changes for restart. See [NVR channel topology](docs/NVR_CHANNELS.md).

### Common Settings (`common.config`)

- `authentication`: selects `none`, `digest`, `ws-security`, or
  `digest/ws-security` (the bundled default). Select the scheme and manage accounts
  in WebUI **Users & authentication**; changes require restart. SOAP services and
  Events/PullPoint enforce the selected mode. Combined mode accepts either mechanism; if both are supplied both are
  verified. See [authentication](docs/AUTHENTICATION.md) for algorithms and faults.
- Accounts are stored in **`users.config`**, with plaintext `login`, `password`,
  `type` (`administrator`, `operator`, `user`) and boolean `enabled`.
  Move existing `users` arrays out of `common.config` and add `enabled` to every
  account. Both files are loaded on startup; changes require restart.
- `authenticationMethods`: lists authentication mode names in the sample
  configuration; the list does not establish implementation support.
- `loggingLevel`: sets the logging threshold. Available levels, from highest to
  lowest severity, are `ERROR`, `WARN`, `INFO`, `DEBUG`, and `TRACE`. For example,
  `INFO` includes errors, warnings, and informational messages; `WARN` includes
  only errors and warnings.
- `loggingOutput`: selects `console` or `file`. File output is written to
  `OnvifServer.log` in the current working directory.
- `portForwardingSimulation`: overrides HTTP and RTSP ports in URLs returned to
  clients when `enabled_for_http` or `enabled_for_rtsp` is `true`. It does not
  change the listening ports or create port forwarding rules. Explicit
  `advertised` port settings take precedence.

### Network Endpoints (`common.config`)

HTTP and HTTPS are both enabled by default (8080 and 8443). Use the WebUI
**Network configuration** page at `/admin/network` or `http.enabled` and
`https.enabled` in `common.config` to select allowed connections. Changes require
restart; at least one listener must stay enabled. See [HTTPS configuration](docs/HTTPS.md)
for certificates, the `advertised.web_scheme` selector and validation. Select
HTTPS as the advertised protocol to announce secure endpoints in Discovery and
related service URLs while keeping both listeners enabled.

`addresses.ipv4` specifies the socket bind address; `addresses.http_port`,
`addresses.https_port` and `addresses.rtsp_port` specify the listening ports. The defaults are `0.0.0.0`,
`8080`, `8443`, and `8554`, respectively.

`advertised.ipv4` specifies the concrete IPv4 address used in URLs returned to
clients for discovery, SOAP services, media, snapshots, replay, and events. It
uses `127.0.0.1` by default. For LAN clients, set it to a reachable server address
or override it with the `ONVIF_ADVERTISED_IPV4` environment variable.

`advertised.http_port` and `advertised.rtsp_port` override the ports returned to
clients. A value of `0` uses the corresponding listening port unless a legacy
`portForwardingSimulation` override is enabled.

When PullPoint uses the main HTTP listener, subscriptions use the advertised HTTP
endpoint. For a separate listener, `advertised.pullpoint_port` overrides the
client-visible port; `0` uses `PullPoint.Port` from `event.config`.

`rtp.port_min` and `rtp.port_max` define the UDP RTP/RTCP port range. The default
range is `50000–50199`; the first port must be positive and even, and the last
port must be larger and odd.

Advertised endpoint settings do not configure NAT or firewall rules. See the
[networking guide](docs/WSL2.md) for deployment examples.

### Device Service (`device.config`)

`DigitalInputs` is an array of emulated digital inputs. Each entry specifies a
`Token`, an `InitialState`, and a `GenerateEvent` flag that controls simulated
event generation for that input. The optional `IdleClosed` flag defaults to
false (normally open). The bundled file seeds two digital inputs,
`digital_input0` and `digital_input1`, when `device_io_state.json` is absent.

The optional `RelayOutputs` array seeds the same configuration. Each entry
specifies a unique `Token`, a `Monostable` flag, a `DelayMilliseconds` value,
and an `IdleClosed` flag. The bundled file seeds two normally open bistable
relays. Both start inactive and unwired.

Each entry in `GetServices` can include an `Enabled` flag. Setting it to `false`
excludes the service from the `GetServices` response; the default is `true`.
This controls service advertisement and does not disable the service handler.

### Device I/O state (`device_io_state.json`)

Use **Input / Output** in the [administration UI](docs/DEVICE_IO.md#administration).
The emulator saves I/O settings and pending counts in this file. It also stores
the revision, generated token sequence, port definitions and virtual wiring.
DeviceIO `SetDigitalInputConfigurations` persists per-input idle polarity
in `Inputs[].IdleClosed`. Saved inputs without that field use normally open
polarity. See the [Digital Input SOAP workflow](docs/DEVICE_IO.md#digital-input-configuration).
Without saved I/O state, legacy configurations without `RelayOutputs` start
with zero relays and preserve their legacy input tokens, initial states and
simulation preferences. Saved I/O state takes precedence over both seed arrays,
including when the saved relay count is zero.
Each port count can be set independently from 0 to 1024. Count changes take
effect on restart. Retained ports keep their tokens, links to retired inputs
are removed, and retired tokens are never reused.

Back up the configuration directory before upgrading. An older binary reads
the original legacy files. Keep the saved I/O state to retain the new settings
if you upgrade again.

### Event Service (`event.config`)

`GetEventProperties.ReadResponseFromFile` controls how the `GetEventProperties`
response is produced. If `true`, the response is read from `ResponseFilePath`
within the `GetEventProperties` section, relative to the configuration directory.
If `false`, the response is generated from the event settings.

Digital Input and relay properties use the standard ONVIF topics. Update any
client filters that reference an old `DigitalInputsAlarm.Topic` override.
See [device I/O event delivery](docs/DEVICE_IO.md#event-delivery).

The `PullPoint` section contains the following settings:

- `UseHttpServerPort`: `true` shares the main HTTP listener; `false` creates a
  separate listener on `PullPoint.Port`.
- `Port`: sets the separate listener's port when `UseHttpServerPort` is `false`.
  The default is `5550`.

Each `PullMessages` request sets its own maximum wait with `Timeout`. The
server accepts fixed durations from `PT0S` through `PT60S`, including
fractional seconds. It returns queued notifications immediately. Legacy
`PullPoint.Timeout` and `IgnoreClientsTimeout` are accepted for configuration
compatibility. See [PullPoint behavior](docs/EVENT_DELIVERY.md#pullpoint-behavior).

The Event service supports up to 32 simultaneous PullPoints. Set
`BasicNotification.Enabled` and configure `BasicNotification.AllowedOrigins`
to opt into HTTP(S) callbacks. See [Basic Notification callbacks](docs/EVENT_DELIVERY.md#basic-notification-callbacks).

### RTSP over HTTP/HTTPS

RTSP/RTP streaming also supports paired HTTP/HTTPS tunnels on the existing web
ports; see [transport selection and client examples](docs/RTSP_HTTP.md).

### RTSP metadata (`common.config`)

ONVIF metadata configuration and streaming are enabled by default
(`rtsp_metadata.enabled=true`, including when the setting is omitted). The
shipped main profile `ProfileToken0` uses `MetadataToken0`. Use the profile's
`GetStreamUri` result to select metadata alone or with video and audio. To
disable metadata streaming, detach its configuration from all profiles through
Media or Media2 before setting `rtsp_metadata.enabled=false`. PullPoint
subscriptions receive notifications independently. Normal Docker runtime builds
include the required GStreamer payloader.

Both shipped metadata configurations enable events and synthetic scene analytics.
The main profile streams both at startup.
Supported controls include event enable/disable, topic and
ItemFilter content filters, and media synchronization points. See
[live RTSP metadata](docs/RTSP_METADATA.md) for SOAP operations, filter examples,
persistence/session behavior and validation commands. Scene frames require
`Analytics=true` in the metadata configuration and an analytics configuration
on the profile. PTZ metadata, compression and multicast
metadata are unsupported.

### Discovery Service (`discovery.config`)

`enabled` controls IPv4 WS-Discovery Probe responses. `interface_ipv4` selects a
local multicast interface; an empty value uses the system default. The
`ONVIF_DISCOVERY_INTERFACE_IPV4` environment variable overrides this setting.

At startup, the server fills the `XAddrs` field in
`server_configs/responses/ProbeMatch.response` with the advertised HTTP endpoint.
Hello, Bye, Resolve, and IPv6 discovery are not implemented.

### Recording, search, and replay

The shipped configuration starts continuous main-stream jobs with 24 hours of
synthetic coverage when there is no saved archive. Use **Recording Storage** in
the administration UI to manage jobs and footage.
Recording Control, Search, and Replay use the same persisted archive. The
service files configure SOAP namespaces. See [recording operations and
simulation limits](docs/NVR_CHANNELS.md#recording).

## Analytics Rules

The Analytics Rules interface supports Motion Region Detector (polygon regions,
arming and sensitivity), Line Detector (polylines and crossing direction),
LineCounting (crossing counts, multiple polylines, report intervals and daily resets),
Field Detector (object presence inside a normalized polygon), License Plate
Recognition (Annex G.3, synthetic plates, region/snap line, repeat intervals,
embedded/downloadable test images and five cycling vehicle datasets, including a motorcycle), and Face Recognition
(Annex G.2, three synthetic identities, reference images, bounding boxes,
object IDs and embedded/downloadable test portraits).
They generate PullPoint events using deterministic synthetic input.
See [Analytics Rules](docs/ANALYTICS.md) for SOAP operations,
configuration, examples and limitations. This feature does not claim Profile M
certification or analyze live video.

## Third-Party Libraries

- [Boost](https://www.boost.org/)
- [GStreamer](https://github.com/GStreamer/gstreamer)
- [Simple-Web-Server](https://gitlab.com/eidheim/Simple-Web-Server)

See the [dependency inventory](docs/DEPENDENCIES.md) for build, runtime, and
test components, their licenses, and inspected package versions.

## License

Copyright (C) 2020-2026 Alim Abaev. The project's original code, documentation,
configuration and project-created assets are licensed under **GPL-3.0-only**,
to the extent copyright applies. Commercial use and redistribution are permitted
under its terms. This program comes without warranty. See [LICENSE](LICENSE)
and [NOTICE](NOTICE). Third-party components retain their own licenses; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

For binary/container releases, download the matching source companion from the
[project's releases](https://github.com/Abay11/onvif_server_emulator/releases).
[Distribution instructions](docs/DISTRIBUTION.md) describe the archives, exact
dependency sources and native-build obligations for each release.
Check older releases individually for matching source assets.

### Live on-screen display

Media2 OSD settings are seeded from the optional `server_configs/osd.config`.
Use `"assets": {}` to disable local image options. To offer images, map each
asset ID to a PNG filename in `osd_images/` under the configuration directory.
The bundled `emulator-mark.png` is original project artwork. Use Media2
`CreateOSD` with an advertised image URI to show it and `DeleteOSD` to remove it.
Remove image overlays before removing their assets from the settings.

The optional `osd_state.json` stores changes made through Media2 and takes
precedence over the bundled overlays after the first successful mutation.
An older configuration directory without either file starts with no overlays.
See [Media2 on-screen display](docs/MEDIA2_OSD.md) for protocol details and
text extensions.
