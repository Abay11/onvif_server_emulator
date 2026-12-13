# ONVIF Server Emulator Architecture

## Purpose and Scope

The project emulates an IP camera or NVR for testing ONVIF clients. It is a C++20
application for Linux: SOAP over HTTP/HTTPS describes and controls the device,
GStreamer delivers media over RTSP/RTP, and WS-Discovery enables device discovery.
Some responses and capabilities are configured in files or hardcoded. The presence
of a service or capability field does not imply full implementation of the standard.

Build instructions are in [BUILD.md](../BUILD.md), configuration is described in
[README.md](../README.md), and the Windows/WSL2 deployment is covered in
[WSL2.md](WSL2.md).

## Public API Contract

The public server API, accepted requests, and emitted responses are required to
follow the applicable [ONVIF specifications](https://www.onvif.org/profiles/specifications/),
service WSDL files, and XSD schemas, including imported definitions. WSDL and XSD
define the message structure and types; the specification also defines the
meaning of parameters, operation behavior, and protocol requirements.

Changes must preserve both syntactic validity (namespaces, actions, element order,
cardinality, types, and allowed values) and semantic correctness (token references,
state transitions, time ranges, units, capabilities, access rules, and faults).
The contract covers SOAP services, discovery, events, media, and replay as
applicable. Advertised capabilities must reflect actual supported behavior.

For each protocol change, identify the specification version, WSDL, and schemas
used, and verify representative requests, responses, and faults. XML schema
validation and semantic behavior tests serve complementary purposes. Existing
fixtures do not override the normative definitions. Intentional simulation
deviations must be documented with their scope and reason.

This is an implementation requirement, not a claim that the current emulator
fully conforms to ONVIF; the limitations described below still apply.

Implementation requirements and intellectual property permissions must both be
respected. Consult the licensing rules in [AGENTS.md](../AGENTS.md#intellectual-property-and-licensing)
before copying specifications, WSDL/XSD files, examples, or generated artifacts,
or changing distributed dependencies. Preserve required notices and provenance.
Technical compatibility does not establish rights to use ONVIF branding or make
an official conformance claim; see the
[ONVIF conformance policy](https://www.onvif.org/conformant-products/).

## Source Map

| Path | Responsibility |
| --- | --- |
| `main.cpp` | Configuration directory selection, logger creation, application startup |
| `Server.h`, `Server.cpp` | Shared settings, HTTP server, subsystem initialization, base URLs |
| `include/IOnvifServer.h`, `src/IOnvifServer.cpp` | Shared context, factory and lazy SOAP service creation, media profile manager |
| `onvif_services/` | SOAP services, operation handlers, discovery, and events |
| `onvif/` | Base ONVIF request handler, recording/search models, notification serialization and scene snapshots |
| `web/` | Embedded administration page, settings/status, detector/rule editing, journal and application restart |
| `utility/DeviceIo.*` | Device-wide input and relay inventory, virtual contacts, simulation and persistence |
| `utility/DetectorControls.*` | Runtime detector/type/rule notification gates shared by all consumers |
| `utility/SystemJournal.*` | Bounded internal operational history, cursors, filtering and detector summaries |
| `utility/ApplicationReboot.*` | Shared response completion and pending restart guard for SOAP and WebUI |
| `RtspServer.h`, `RtspServer.cpp` | GStreamer RTSP server, live streams, synthetic replay |
| `rtsp/` | Metadata appsrc bridge, subscriptions, scene readers and media lifecycle |
| `utility/` | XML/SOAP/HTTP, authorization, media profiles, audio/video/PTZ configuration readers, date and time |
| `include/`, `src/onvif_services/` | Logging interfaces and service configuration loader |
| `server_configs/` | JSON `.config` files, XML response templates, snapshot JPEG |
| `unit_tests/` | Boost.Test suites, fixtures, separate Python network smoke test |
| `Simple-Web-Server/` | Git submodule providing an HTTP server based on Boost.Asio |
| `docker/`, `scripts/windows/` | Container builds, mirrored WSL2 deployment, Windows firewall configuration |

## Startup and Component Relationships

```mermaid
flowchart TD
    Main[main.cpp: configuration and logger] --> Server[osrv::Server]
    Server --> HTTP[Simple-Web-Server / HTTP]
    Server --> Context[IOnvifServer / service factory]
    Context --> SOAP[Analytics, Device, DeviceIO, Imaging, Media, Media2, PTZ, Recording, Receiver, Search, Replay]
    SOAP --> HTTP
    Context --> Profiles[MediaProfilesManager]
    Profiles --> JSON[channels.config]
    Server --> Events[Event service / NotificationsManager / PullPoint]
    Server --> EventSource[Shared event source]
    EventSource --> Events
    EventSource --> RTSP
    EventSource --> Journal[Internal system journal]
    Journal --> Admin[WebUI JSON journal]
    Events --> HTTP
    Server --> Discovery[IPv4 WS-Discovery / UDP]
    Server --> RTSP[GStreamer / RTSP / RTP]
```

1. `main.cpp` accepts an optional first argument specifying the configuration
   directory. The default is `./server_configs`, relative to the current working
   directory. `common.config` selects the logging level and output (`console` or
   `file`, with file output written to `OnvifServer.log`).
2. `Server` is created through a `shared_ptr`. Its `IOnvifServer` base creates the
   shared HTTP server and `MediaProfilesManager`. Server initialization loads the
   active catalog from `channels.config`.
   The service factory uses `shared_from_this()`.
3. `Server::init()` loads shared settings, sets the HTTP bind address and port,
   creates a digest session, and shares the manager's authoritative profile tree.
4. Discovery is initialized and started before event generators: a bind or
   multicast interface join failure must abort startup at this stage.
5. `Run()` registers the SOAP services, including Receiver when enabled.
   The Event service is then initialized
   separately, the RTSP server is created, and the Asio context for response delays
   is started.
6. `Server::run()` binds each enabled HTTP/HTTPS listener synchronously,
   starts RTSP, then dispatches web requests on a shared Asio context. HTTPS uses
   the same route handlers through an optional TLS stream adapter; see [HTTPS](HTTPS.md).

HTTP, discovery, events, and RTSP use separate event loops. Discovery has its own
Asio context and worker thread; `EventSource` owns the event context and worker,
with PullPoint timers on that context. RTSP runs a GLib main loop in a separate
thread. An additional Asio
context in `Server` handles simulated network delays in the Event service.

## Administration WebUI

`Server::init()` registers the embedded WebUI on the shared HTTP server used by
both listeners. A fixed route table combines the shared HTML shell with one
section fragment and its scripts. Overview is at `/admin/`. CMake embeds the
shell, fragments, styles and scripts into the executable. Each page refreshes
shared reachability and session status. Journal and detector polling end when
the browser leaves their respective pages. Recording Storage loads on entry,
and System owns the restart dialog and reconnection. The JSON API selects
non-secret startup settings and reads current media profile associations from
the manager's shared tree. The configuration editor
validates complete JSON documents, checks media references and native metadata/analytics
semantics, then persists before replacing the shared media tree. Other service files
are saved for restart. Opaque revisions reject stale edits, and write errors have
a separate HTTP 507 response. See [Configuration administration](CONFIGURATION_UI.md).
It exposes reachability,
uptime and a per-run instance ID. The restart API and ONVIF `SystemReboot` use the
same response-completion helper and pending flag, replacing the process image
only after sending the acknowledgement. WebUI routes require a browser session
for an enabled ONVIF administrator account, independently of the SOAP authentication
mode. The Users & authentication panel saves account creation, deletion, enabled
flags and the selected SOAP scheme through the configuration API for restart;
active accounts and sessions retain their startup values until then. Account
saves must retain an enabled administrator. `WebAuthentication` owns eight-hour sessions in memory; page/API guards run
before their handlers. Restart discards sessions. A separate
`SystemJournal` records structured lifecycle/client events and detector summaries
directly from the publication path, ahead of external consumer queues. The WebUI
reads this bounded history by cursor over its own JSON API, without an ONVIF
subscription or metadata bridge. The detector panel uses the shared AnalyticsRules
model for persisted rule CRUD and separate notification gates before
journal/subscriber enqueueing. Detector settings are schema-validated and saved
to event.config before rescheduling timers on the event worker. The worker
commits custom definitions and their schedules together. Discovery and new
PullPoint subscriptions read the same immutable catalog. Custom events
resolve source bindings against the active analytics snapshot before publication. Manual steps use
the same generator method as timer ticks and respect enabled gates while
bypassing automatic mode. Canvas geometry editing uses canonical source
bounds and native rule parameters; see [Detector administration](DETECTORS_UI.md). See
[Administration WebUI](WEB_UI.md) for endpoints, access, assets and validation.

The Live video OSD panel reads the active video source configurations and uses
the same durable catalog as Media2. Source-scoped revisions cover writes from
both interfaces. The RTSP compositor reads newly published snapshots in open
sessions. See [Live video OSD](WEB_UI.md#live-video-osd).

## SOAP Request Handling

Most services inherit from `IOnvifService`. `OnvifServiceFactory` maps a service URI
to a class and configuration file name. `IOnvifService::Run()` reads XML namespaces
from the service settings, obtains the XAddr path from `device.config` /
`GetServices`, and registers a POST route on the shared HTTP server.

A typical request follows this path:

1. The HTTP route passes the body to `exns::Parser` from `utility/XmlParser.*`.
2. The shared `RequestHandler` in `IOnvifService.cpp` extracts the operation name
   from the SOAP body and finds a handler in the service's `Handlers()` list.
3. The shared authentication helper verifies HTTP Digest or WS-Security credentials
   and the handler's access class according to the selected mode. A separate
   authorization step applies the explicit ONVIF default role policy before handler
   execution; insufficient rights produce HTTP 400 with Sender/ter:NotAuthorized.
4. A handler derived from `OnvifRequestBase` builds the response using
   Boost.PropertyTree and the `SoapHelper` / `HttpHelper` functions.
5. Known media profile errors become SOAP faults. An unknown operation returns
   HTTP 400; an unhandled exception returns HTTP 500.

The Event service is implemented separately through `event::init_service()` and
`utility::http::RequestHandlerBase` handlers; it does not use `IOnvifService`.
Its dispatch, authentication, and error handling need separate review when changing
shared SOAP service behavior.

`AUTH_SCHEME` supports `none`, `ws-security`, `digest`, and `digest/ws-security`
(the bundled default).
Both dispatchers call `utility/RequestAuthentication` and share one Digest/UsernameToken
session for nonce tracking. The session implements MD5, SHA-256, SHA-512-256 and
WS-Security UsernameToken PasswordDigest/PasswordText. Roles and disabled accounts
apply to both mechanisms. See [authentication](AUTHENTICATION.md) for the protocol
references, credential file format, replay windows, and scope limits.

## Configuration and State

`ServiceConfigs` reads JSON through Boost.PropertyTree from `<service name>.config`.
Names are case-sensitive and use lowercase snake_case without spaces, such as
`device.config`, `device_io.config`, `media2.config`, `recording_search.config`,
and `replay_control.config`.
Settings are read during component construction or initialization; there is no
shared hot-reload mechanism. Device `SystemReboot` restarts the executable with
Linux `execv` after sending its response, rereading all configuration on startup;
see [Application Reboot](SYSTEM_REBOOT.md).

- `common.config`: bind/advertised endpoints, RTP range, authentication,
  logging, delay simulation, and the RTSP input file.
- `channels.config`: active channel topology at startup and saved media catalogs.
  See [NVR channel topology](NVR_CHANNELS.md).
- `users.config`: plaintext accounts, roles, and enabled flags shared by both authentication mechanisms.
- `device.config`: device description, service list and XAddrs, and seeds for
  Digital Inputs and Relay Outputs. `Enabled` in `GetServices` controls service advertisement;
  Recording Control and Receiver also use it to control route registration.
- The media manager projects active channel catalogs into the shared
  `ProfilesConfig()` tree. Metadata factories receive immutable settings and
  compiled filters.
- `event.config`: namespaces, event properties, generators, and PullPoint settings.
- `discovery.config`: discovery enablement and local multicast interface selection.
- Other service `.config` files: data for the corresponding SOAP operations.

`MediaProfilesManager` uses `ConfigsReaderWriter` to persist active profile
changes to `channels.config`. The server installs a pre-save hook that validates the serialized
full candidate with the bundled JSON Schema checker before creating a temporary
configuration file. The validated bytes are then atomically renamed into place.
WebUI schema errors carry field paths into a modal while retaining the draft;
see [configuration validation](../schemas/README.md#server-save-gate-and-webui-errors).
Profile mutation and archive writes require a writable configuration directory.
Snapshots are served from `rs/snapshot.jpeg`, rather than extracted from the
current RTSP stream.

## PTZ simulation

The server owns a PTZ controller keyed by the node tokens in the channel
catalog. PTZ SOAP, the administration page, and the tour scheduler route table
use the same live profile resolver. The admin API also checks the explicitly
selected channel. Both HTTP entry points acquire the media catalog lock before
the controller lock. Profiles attached to the same node share position,
presets, home, and accessories. Tours belong to the profile that created them.
At startup the controller restores the PTZ checkpoint when present. Without a
checkpoint, it can load a set of initial presets and tours from `ptz.config`
after checking the normalized node and startup profile routes.

The controller publishes a sampled view of motion, latest recall outcome,
active tour owner and spot, and timed washer activity. These observations live
in memory. Preset and tour writes save through the same controller. The
admin API compares definition versions while holding its lock and creates a
complete tour in one durable transaction. The scheduler advances motion and
publishes committed notifications through the shared Event source. HTTP
shutdown joins the scheduler and checkpoints the last sampled position.
See [PTZ configuration and behavior](PTZ.md).

## Network Addresses

`ServerConfigs` separates socket binding from addresses returned to clients:

| Setting | Meaning |
| --- | --- |
| `addresses.ipv4`, `http_port`, `https_port`, `rtsp_port` | Listening address and ports; defaults: `0.0.0.0`, `8080`, `8443`, `8554` |
| `advertised.ipv4` | Concrete IPv4 used in client URLs; default: `127.0.0.1` |
| `ONVIF_ADVERTISED_IPV4` | Environment override for `advertised.ipv4` |
| `advertised.http_port`, `rtsp_port`, `pullpoint_port` | Client ports; `0` selects the listening port subject to the rules below |
| `portForwardingSimulation` | Legacy HTTP/RTSP client port overrides; explicit advertised ports take precedence |
| `rtp.port_min`, `port_max` | UDP RTP/RTCP pool; default: `50000–50199`, with an even first port and odd last port |

HTTP/HTTPS are independently enabled by `http.enabled` / `https.enabled` (both true
by default). HTTPS uses `advertised.https_port` or its listening port. When HTTP
is disabled, `HttpAddress()` selects HTTPS for all advertised web URLs.
`advertised.web_scheme=https` also selects HTTPS while both listeners remain
enabled; `auto` preserves HTTP preference when available. A separate PullPoint
listener follows the same protocol selection. The WebUI Network configuration
section edits these settings separately from media configuration.

URLs are built through `HttpAddress()`, `RtspAddress()`, and `PullPointAddress()`.
Device GetServices uses `PlainHttpAddress()` or `HttpsAddress()` according to the
actual request transport, independently of the advertised web preference.
PullPoint on the shared HTTP listener uses the advertised HTTP endpoint; a separate
listener uses its advertised port or `PullPoint.Port`. Advertised settings and
forwarding simulation do not create NAT or firewall rules.

WS-Discovery accepts IPv4 Probes on UDP `3702`, joins multicast group
`239.255.255.250`, and sends unicast ProbeMatch replies. `interface_ipv4` selects
a local interface; `ONVIF_DISCOVERY_INTERFACE_IPV4` overrides it. XAddrs in
`responses/ProbeMatch.response` is replaced with the HTTP endpoint during
initialization. Hello/Bye/Resolve and IPv6 discovery are not implemented.

## Media Streams and Recordings

Live profile URIs use a stable path per profile. Synthetic streams with matching
encoding and effective [Media2 OSD output](MEDIA2_OSD.md)
share a video producer before RTP payloading. The fixed `/Live&HighStream`
and `/Live&LowStream` mounts remain available for manual clients. Replay
uses an archive-specific path resolved by ONVIF Replay Control.

The OSD catalog serializes mutations and replaces the state file before publishing
a read-only snapshot. The live compositor uses the active profile’s source
configuration, channel and PTZ node. The RTSP worker regroups subscriptions when
output diverges or becomes compatible. File-backed and alias streams refresh
from the same snapshot inside their compositor.

Live video and replay use baseline JPEG over RTP. The catalogs and archive
snapshots supply resolution, frame rate, and JPEG quality. Both Media services
report JPEG and derive encoder options from the selected catalog entries.
JPEG configuration reads omit the optional rate-control block because output
bitrate varies with the image. Encoder writes update both catalogs atomically
and refresh affected live RTSP mounts. The file source uses an explicit JPEG decoder.

Protocol references for this change are [ONVIF Streaming 26.06 §5.1.4](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf),
[RFC 2435](https://www.rfc-editor.org/rfc/rfc2435),
[Media WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/media/wsdl/media.wsdl),
[Media2 WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver20/media/wsdl/media.wsdl), and
[ONVIF types XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd).

A profile resolves forward audio from its
attached channel-owned source and encoder. The effective input and RTP format
determine when the RTSP server replaces a mount and releases its old session
media. The manual aliases use the startup audio settings. Factories share a
bounded UDP port pool and support RTP/RTCP over UDP, interleaved RTSP/TCP, and
paired GET/POST RTSP tunnels. See [NVR live audio](NVR_CHANNELS.md#forward-audio)
and [RTSP over HTTP/HTTPS](RTSP_HTTP.md).

Eligible live profiles accept ONVIF audio backchannel through the same URI.
Tagged media has one client-to-server audio track and a private receive session.
RTP payload selection, destination state, and capture finalization are independent
of the shared video producer. The RTSP session reserves the channel across all
of its profiles. See [audio backchannel](RTSP_BACKCHANNEL.md).

Metadata configuration/streaming is enabled by default through
`common.config` (`rtsp_metadata.enabled=true`); an explicit false disables it. Media/Media2 expose event metadata configurations
and profile associations. Profile-specific stable RTSP URIs have an application
track only when metadata is attached; per-profile factories retain immutable
settings. Persisted changes replace factories for new connections while active
sessions retain their snapshots. Startup installs profile URIs, and deletion
removes obsolete mounts. The bridge polls independent bounded source queues on
the RTSP GLib context and requests fresh filtered property state for metadata
PLAY and media synchronization points. See [RTSP Metadata](RTSP_METADATA.md).

`onvif/RecordingArchive.*` stores recordings by token, tracks within their
recordings, and jobs and Receivers under their own tokens. Each track keeps
its own timeline and references the source snapshot and job for each span.
The WebUI uses the channel association and its attached job. Recording
Control, Recording Search, and Replay share the archive. The server owns a scheduler that waits on
monotonic phase deadlines. With `recording.initialize_archive` enabled and no
saved archive, startup snapshots each channel's first video stream and saves
the initial 24-hour spans and Active jobs together at a shared UTC boundary.
Archive reads and writes serialize phase transitions under the archive mutex,
and each save publishes its state after the archive
file is replaced. A failed transition logs the error and retries after one
second. Shutdown joins the scheduler and checkpoints the open intervals.
Recording Search selects source snapshots from the track intervals at the requested
time. Replay describes the current track tokens and checks their coverage for each
PLAY request. The video compositor uses the selected archive time and the frame's
position within the active segment to render a local `yyyy-MM-dd HH:mm:ss` label
before JPEG encoding. The RTP timestamp element uses the same segment position
for the UTC `0xABAC` timestamp. A seek updates both at the new segment. Playback
uses a fixed label independent of the live OSD catalog. The Receiver worker
updates availability independently of the archive
mutex. Committed changes are queued for Event subscribers. For configuration and playback scope,
see [NVR channels](NVR_CHANNELS.md#recording).

Unpaced forward archive PLAY merges the SETUP tracks with coverage in the
selected span. Each track publishes stamped RTP access units to its own bounded
queue. A dispatcher compares the archive NTP timestamps and breaks ties by track
index. It keeps fragments in RTP sequence order and holds completion BYEs until
all selected media has crossed the transport. Interleaved TCP uses the existing
connection writer and waits for each submitted batch to be written before
submitting another. UDP sends in the same order from the negotiated sockets.
Paced playback follows the GStreamer transport clocks.

An accepted Immediate PLAY stops the previous dispatcher before the response
and starts the replacement after it. An invalid range leaves delivery running.
Pause, teardown, disconnect, and shutdown discard pending media and wake blocked
producers for the affected session.

Each PLAY uses a finite coverage snapshot. Even a request with an open end runs
only through the selected span in that snapshot. Extending an already running
PLAY as recording continues is outside the simulator's scope. A final access
unit signals track completion with T. It also signals E when that track reaches
a closed coverage boundary. See [ONVIF Streaming 26.06, §§6.3, 6.5.2, 6.8–6.11](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf)
and the [pinned Replay WSDL and schema references](NVR_PROTOCOL.md).

### Replay session configuration

Replay Control implements SOAP 1.2 `GetReplayConfiguration` (`READ_MEDIA`) and
`SetReplayConfiguration` (`ACTUATE`). The getter reports the replay session
timeout as an XML Schema duration such as `PT60S`. The setter accepts fixed
durations that resolve to whole seconds from 10 through 3600, inclusive. For
example, `PT1M30S` reads back as `PT90S`. An accepted setting takes effect
in the running server, and restarting restores 60 seconds. Both Replay
`GetServiceCapabilities` and Device `GetServices` report
`SessionTimeoutRange="10 3600"` in seconds.

Archive and legacy replay sessions select the current timeout on their first
successful RTSP SETUP, including SETUP through HTTP and HTTPS tunnels. The RTSP
`Session` header signals the selected value, with an omitted timeout indicating
the RTSP default of 60 seconds. Additional tracks and later SOAP writes preserve
the established session's timeout. Live sessions keep their own timeout policy.
Session-bound RTSP requests and unicast RTCP receiver reports renew replay
sessions. The session pool checks for expiration every five seconds, and a
request using a removed session ID receives RTSP 454.

The emulator supports the deprecated SOAP timeout field for clients that still
use these operations. The supported bounds and runtime lifetime are emulator
policy. The protocol references are [Replay Control 21.12, §§5.2–5.5](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf),
the [Replay WSDL, schema version 21.06](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/replay.wsdl),
the [ONVIF types XSD from the June 2026 set](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd),
[ONVIF Streaming 26.06, §5.2.2.2](https://www.onvif.org/specs/2606/ONVIF-Streaming-Spec-v2606.pdf),
and [RFC 2326, §12.37](https://www.rfc-editor.org/rfc/rfc2326#section-12.37).
The implementation applies the timeout with the [GStreamer RTSP session API](https://gstreamer.freedesktop.org/documentation/gst-rtsp-server/rtsp-session.html#gst_rtsp_session_set_timeout).

## Analytics Rules

The Analytics service implements the Rules interface for
`tt:MotionRegionDetector`, `tt:LineDetector`, `tt:LineCounting`, `tt:FieldDetector`, `tt:LicensePlateRecognition` and `tt:FaceRecognition`. A shared `utility::AnalyticsRules`
validates and stores rule snapshots, alarm state and object history under a mutex.
`utility::line` handles Line Detector parameters and geometry. SOAP mutations persist rules
through the media manager; synthetic event generators read the shared snapshot
without accessing the manager from the event thread. Media and Media2 serialize
rules from the manager's current tree. The Analytics service also uses that tree
for supported-module options and shares installed-module serialization with Media
and Media2. Tracker parameter updates acquire the catalog lock before the
analytics snapshot lock. A successful save updates the snapshot used to publish
tracker frames for each analytics configuration.

The fixed `ObjectTracker`, `LicensePlateRecognition` and `FaceRecognition` modules
publish immutable scene snapshots from the same samples used by Line Detector,
Line Counting, Field Detector, License Plate Recognition and Face Recognition.
The per-source line simulator also runs a 200 ms scene timer on the EventSource
worker. Its intermediate observations interpolate the synthetic position and
publish to the same tracker buffer, leaving rule evaluation to the configured
Line Detector timer and manual triggers. Both paths use the same object ID and
record the simulator sample UTC. Each module has its own Frame.Source and state. LPR observations
include LicensePlateInfo and share plate geometry, confidence and sample UTC with
recognition events, independently of rule filtering and event throttling. Plate
objects reference a Vehicle parent with type, RGB color and speed; plate objects also expose a 240x120 synthetic PNG preview through ImageRef and a matching
embedded Image on the sampled object; retained frames share immutable image assets.
`onvif/SceneDescription` bounds retained frames
and objects; each RTSP bridge reads independently by video source and analytics
configuration, without accessing the media manager. Metadata settings separately
select events and analytics. Line crossing notifications are non-property events and have no
synchronization state. `utility::counting::State` tracks counts, per-object passages,
report deadlines and daily resets; only its rule configuration is persisted.
Counting reuses the Line Detector synthetic object samples. A separate configurable
event timer (30 seconds by default) flushes aggregated counts and evaluates reset
schedules even without object motion. Counting is a property and participates in synchronization through
its own generator. The injected clock in `AnalyticsRules` makes deadlines testable
without sleeping. Field Detector uses the same object samples and tracks zone occupancy
across objects, with its own synchronization and lifecycle event generator.
`utility::field` validates normalized polygons and evaluates point membership.
`utility::lpr` validates License Plate Recognition parameters; a dedicated synthetic
sampler emits non-property recognition events with a structured LicensePlateInfo
ElementItem, vehicle information, speed/direction, a bounding box and optional
base64 images and image URLs. The sampler cycles five vehicle datasets with independent per-plate trajectories.
The shared context loads their ten plate-only and vehicle test PNGs once
and registers separate static image GET routes using their corresponding bytes. Rule-local plate
history enforces the repeat interval and snap line. A separate Face Recognition
sampler cycles three synthetic identities and test portraits, sharing rule persistence
and emitting non-property recognition notifications with reference/image URLs,
base64 images, normalized rectangles and face/person IDs.
See [Analytics Rules](ANALYTICS.md) for the normative
references, configuration, simulation deviations, and validation commands.

## Events and Lifecycle

`Server` owns a shared `EventSource` and injects it into the Event service and
RTSP server. `NotificationsManager` adapts that source to HTTP PullPoint;
the opt-in RTSP bridge delivers the same events as metadata. `Server::init()` supplies
registrations for additional `IEventGenerator` implementations, pairing a factory
with its topic and Source/Data field descriptions for `GetEventProperties`.
Event service invokes these factories with its
configuration, the source's Asio context and logger before starting generator
timers, and the source owns the resulting generators. Its worker serializes
generator and PullPoint operations. Factories capture shared
dependencies by value; each generator retains the dependencies needed by its
callbacks. Concrete analytics detectors are assembled in `Server`, so another
rule event generator can be registered without changing the Event service API.

Each consumer owns a bounded queue of immutable notifications. `PullPoint` adds
wait and expiration timers. Digital input, motion, cell motion, and
audio generators publish through Boost.Signals2 into the shared source. Subscription paths
have the form `/onvif/event_service/sN`; supported operations include PullMessages,
Renew, SetSynchronizationPoint, and Unsubscribe.

Subscriptions receive distinct paths and initial property states. Connecting a
subscriber does not reset generator timers. MessageLimit preserves the unsent
remainder; synchronization appends property states without clearing pending
transient events. Queue overflow records loss and permits property resynchronization.
See [Shared Event Delivery](EVENT_DELIVERY.md) for ownership, queue limits,
contract references, validation and subscription deadlines.

PullMessages responds when an event is available or the request's Timeout
expires. The Event dispatcher validates fixed durations through 60 seconds
before the Event worker starts the monotonic wait and extends the lease for it.
`PullPoint.UseHttpServerPort=true` uses the main HTTP server; `false` creates a
separate listener on `PullPoint.Port` (default: `5550`).

On SIGINT or SIGTERM, the main web loop exits and RTSP drains active audio
backchannel destinations. `Server` stops discovery, releases the work guard of
its own Asio context, and joins that context's thread. RTSP destruction closes
clients and sessions, stops metadata subscriptions, quits its private GLib loop,
and joins its worker. Event teardown closes the separate subscription listener
and joins the Basic Notification callback executor when enabled. The Event
service keeps file-level state and rejects
reinitialization. Correct reinitialization of all subsystems and independence of multiple
servers in a single process cannot currently be assumed. `SystemReboot` replaces
the process image rather than reinitializing these objects. Linux closes all
non-stdio descriptors at exec and removes the old worker threads; PID, arguments,
environment and working directory are retained.

## Build and Validation

The root CMake project creates the `onvif_server` static library and the `main`
application. Dependencies include CMake 3.16+, C++20 with support for the
`std::format` calls used in the sources, Boost, pkg-config, and GStreamer RTSP
Server. `Simple-Web-Server` is a submodule. If its files are missing, CMake attempts
to initialize it through Git.

`ENABLE_UNIT_TESTS` defaults to off. Enabling it builds the Boost.Test-based
`test_executable` and registers one CTest test, `test1`, containing suites for XML,
configuration, authorization, services, profiles, recordings, and events.
For a build in `build/`, CTest runs it from
`build/unit_tests/fixtures/build/unit_tests`. CMake copies the required configuration
and test data layout into the build tree so tests that modify files do not alter
the source checkout.

`unit_tests/network_smoke.py` runs separately against a running emulator with
default service settings and authentication disabled. It checks SOAP, advertised
URLs, snapshots, unicast/multicast discovery, and video/audio RTP over TCP/UDP.
It does not start the server or configure the network. Windows/VMS acceptance
checks on the actual environment are described in [WSL2.md](WSL2.md).

The Dockerfile provides a `dev` development target and a final `runtime` image.
Both include the same pinned GStreamer metadata payloader, so the development
image supports the application's default metadata setting. The development image
also includes the compiler, build tools and Python metadata validation tools;
the runtime contains the application, configuration and runtime dependencies.
Plugin packaging and isolated transport checks are documented in the
[metadata development guide](../experiments/rtsp_metadata/README.md).
The mirrored WSL2 development Compose configuration uses host networking and
requires Docker Engine inside WSL. Both Compose files build from the local checkout.
See [BUILD.md](../BUILD.md) and the networking guide for these workflows.
