# Shared event delivery

The emulator generates each live notification once and distributes immutable
messages to independent consumers. HTTP PullPoint uses this source. The RTSP
server receives the same `IEventSource` dependency. [RTSP metadata](RTSP_METADATA.md)
uses that source and is enabled by default. Media/Media2 configuration and profile
associations select the metadata track and its event filters.

## Ownership and execution

`Server` constructs a shared `event::EventSource`. Event service initialization
registers its configured generators on this source and calls `Run()` once.
Subscribing, synchronizing or unsubscribing does not restart generator timers.

`EventSource` owns a single Asio worker. Its `Invoke()` helper serializes generator
registration, snapshots and PullPoint state changes, including HTTP requests that
arrive on another thread. Calls already on the event worker execute directly.
Generator callbacks publish through this executor. Registration is finished before
`Run()`; repeated `Run()` calls have no effect.

`IEventSource::Subscribe()` returns an independently owned `EventSubscription`.
By default it queues the current Initialized property states. A consumer can omit
that initial snapshot. `Synchronize()` appends property snapshots to just the
specified queue, preserving pending transient notifications. Generators without
property state contribute no initialization messages.

Consumers can call `Take()` from another thread. Each batch contains shared
pointers to const notifications, a dropped-message count and a synchronization
flag. `AsyncWait()` posts one readiness callback to the consumer's Asio context;
it does not execute consumer code on the publishing path. Keep that context alive
until the subscription is closed and any running callback finishes. Capture
consumer dependencies weakly in callbacks. `CancelWait()`/`Close()` invalidate
queued callbacks; they do not interrupt an already executing callback.

The source retains weak subscription references. Destroying a handle closes its
queue. Source destruction disconnects generators, cancels their timers, closes
remaining queues, stops the worker and joins it. Owners must release the source
from outside its worker. Event-service teardown releases its PullPoints before
the server's source dependency is destroyed. The separate subscription
listener stops and joins before the subscription managers are released.
Existing global Event-service state still
limits restart and multi-server support. RTSP subsystem cleanup is
described in [RTSP metadata](RTSP_METADATA.md#lifetime-and-cleanup).

## Queue limits and recovery

The default queue permits 256 notifications and 4 MiB of serialized notification
payload per consumer. These are internal `EventQueueLimits`, not a new config
file schema. The byte limit measures XML payload size, not total allocator or
shared-message memory usage.

On overflow the queue drops its oldest notifications until the new one fits.
A single notification larger than the byte limit is dropped. Other consumers
continue independently. Loss produces a log warning, a per-batch dropped count
and a sticky synchronization flag. A consumer should drain its bounded backlog
and ask the source for property state again. The flag clears only when a complete
snapshot can be queued without another loss. Transient events cannot be recovered
by a property snapshot; no transient replay or persistent notification storage
is implied.

PullPoint attempts property resynchronization before returning messages after
overflow. If a snapshot itself exceeds queue limits, loss remains reported and
subsequent pulls retry. Consumers must choose limits large enough for the desired
property snapshot and embedded image notifications.

## PullPoint behavior

- Events `GetServiceCapabilities` and Device `GetServices` with capabilities
  enabled publish the same Events capabilities. `MaxPullPoints` is 32. Creation
  beyond the limit returns `wsnt:SubscribeCreationFailedFault`. Expiry and
  unsubscribe release capacity.
- Subscriptions receive unique paths (`s0`, `s1`, ...) and independent queues.
  Lookup compares complete paths, so `s1` cannot match `s10` or an appended path.
- Creation queues Initialized states. Synchronization appends fresh property
  states without clearing transient events already waiting for delivery.
- Each PullMessages request supplies its own maximum wait. The server accepts
  fixed durations through `PT60S`, including fractional seconds. `PT0S`
  polls the queue immediately. A matching notification completes the wait early.
  An empty response reports the current UTC time and the renewed termination time.
- PullMessages respects MessageLimit and leaves remaining messages queued.
  The batch can contain up to 256 notifications, subject to the queue's byte
  limit. A positive MessageLimit above this capacity succeeds. A fixed duration
  above 60 seconds returns `PullMessagesFaultResponse` with both supported limits.
  Missing, malformed, and negative durations return a SOAP Sender fault. Durations
  with nonzero years or calendar months also return a Sender fault because the
  emulator measures elapsed time and has no calendar reference for the wait.
  A second blocking request for one subscription receives an
  `wsnt:UnableToGetMessagesFault` instead of replacing the first request.
- Creation and renewal accept positive fixed XML Schema durations and future UTC
  timestamps ending in `Z`, up to 365 days ahead. The emulator rounds fixed
  durations up to microseconds and rejects nonzero calendar months and years.
  An omitted or nil initial time and a nil renewal time select 60 seconds.
  Responses report UTC, and expiry uses a steady clock. An unacceptable time
  returns a typed WS-BaseNotification fault with the supported time range.
- A valid pull extends the subscription through the requested wait and for
  at least that wait after the response. A pull preserves a later explicit
  deadline. Unsubscribe cancels the subscription's timers and readiness wait.
  A pending pull that closes receives `wsrf-r:ResourceUnknownFault`, as do requests
  to expired or removed references. These faults use HTTP 500 and the ONVIF
  WS-Addressing SOAP fault action.

### Topic filters

Omit the Filter or send an empty Filter to receive all available topics. To limit
delivery, add a `wsnt:TopicExpression` under `tev:Filter` in
`CreatePullPointSubscription`. If the filter contains several topic
expressions, an event must match all of them. Declare any topic prefixes in
scope on the expression element. Namespace URI and path determine a match,
so clients can choose their own prefixes.

- WS-Topics Concrete selects one exact path, such as
  `camera:RecordingConfig/JobState`.
- ONVIF ConcreteSet supports exact paths, alternatives separated by `|`, and
  inclusive subtrees. For example, `camera:RecordingConfig//.` selects supported
  topics under that path, including the path itself if it is a supported topic.
- The same selection applies to creation, live notifications, explicit
  synchronization and recovery after overflow. Renewal retains the selection.
  Excluded notifications consume no queue slots or pull limit and leave a pending
  pull waiting for matching traffic. Snapshots defer entries when inserting them
  would evict a queued transient notification.
- An unsupported dialect returns `TopicExpressionDialectUnknownFault`, malformed
  syntax returns `InvalidTopicExpressionFault`, and a valid expression with no
  supported topics returns `TopicNotSupportedFault`. Unsupported filter
  elements return `InvalidFilterFault` with their QNames. Rejected requests
  allocate no PullPoint.
- Generated and configured-file `GetEventProperties` responses advertise
  Concrete, ConcreteSet and the ONVIF ItemFilter message-content dialect.

### Message content filters

Use `wsnt:MessageContent` with dialect
`http://www.onvif.org/ver10/tev/messageContentFilter/ItemFilter` to test emitted
`SimpleItem` names and values and `ElementItem` names in Source, Key and Data.
For example, `boolean(//tt:SimpleItem[@Name="LogicalState" and @Value="true"])`
matches a simple item with both attributes on that item. Bind `tt` to the ONVIF
schema namespace where the expression appears. Boolean expressions support
`and`, `or`, `not` and grouping. The emulator bounds expressions to 4096 bytes
and limits nesting to 32 parser levels. Topic and content filters both apply before
enqueue during initial delivery, live publication and synchronization.
Malformed ItemFilter expressions return `wsnt:InvalidMessageContentExpressionFault`.

Legacy configurations can still include the deprecated `PullPoint.Timeout`
and `IgnoreClientsTimeout` fields. The supported subscription policies exclude
ChangedOnly and UseRaw. Media/Media2 exposes independent
[RTSP metadata filters](RTSP_METADATA.md#supported-settings-and-filters).

### Basic Notification callbacks

Set `BasicNotification.Enabled` to `true` in `event.config` and list the
allowed callback origins in `BasicNotification.AllowedOrigins`, for example
`["http://192.168.1.20:19081", "https://events.example.net"]`. Restart the
emulator to apply the settings. The default configuration leaves this feature
disabled and advertises `MaxNotificationProducers=0`. When enabled, the service
advertises one producer endpoint and accepts up to 16 concurrent callback
subscriptions. Origins include the scheme, host and effective port. IPv6
literals use brackets in callback URLs. HTTPS verifies the certificate using
the application environment's trust store.

`wsnt:Subscribe` returns a distinct subscription endpoint (`n0`, `n1`, ...).
It uses the configured shared or separate subscription listener and supports
Renew, Unsubscribe and SetSynchronizationPoint. Each callback uses
the same topic and content evaluation as PullPoint. Delivery uses an
independent bounded queue and a five-second I/O deadline. A failed delivery
drops the attempted batch and subsequent notifications can still be sent.
The callback client sends no caller credentials and follows no redirects.

## Custom detector events

Saved custom detectors add transient topics to both generated and configured-file
`GetEventProperties` responses. The service reports `FixedTopicSet=false` and
advertises its custom WS-Topics namespace definition at the returned
`TopicNamespaceLocation`. Disabled detectors and detectors with unavailable
source bindings retain their descriptions. The topic and field names use
`urn:onvif-server-emulator:custom-events` for custom QNames. Custom topics
under ONVIF branches use qualified WS-Topics extension roots. Within a custom
branch, descendants use unqualified child names. The configured response
template and its branch inventory are loaded at startup. Restart after editing
the response template on disk.

A subscription must match a supported topic at creation. Its namespace-resolved
filter applies to subsequent publications, so a matching subtree can receive
new descendants. An exact subscription continues to use its original path
after a rename. Events already in the subscription's queue remain available
under the delivery limits. Manual and automatic custom events share the
PullPoint, journal and RTSP event metadata publication path. They omit
`PropertyOperation` and have no synchronization state. Metadata uses the bound
video source and analytics configuration for routing. Fixed Source values
appear in the payload and carry no routing association.

Custom detectors simulate scalar events. Their values and timer are
administrator-defined. Double fields support the finite subset of
`xs:double`. See [custom detector administration](DETECTORS_UI.md#custom-detectors),
[ONVIF Core 26.06 §§9.4 and 9.6–9.7](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf),
[Pinned Events WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/events/wsdl/event.wsdl),
[Pinned ONVIF types XSD](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd),
[WS-Topics 1.3](https://docs.oasis-open.org/wsn/wsn-ws_topics-1.3-spec-os.htm),
[WS-BaseNotification 1.3](https://docs.oasis-open.org/wsn/wsn-ws_base_notification-1.3-spec-os.htm),
and [XML Schema Datatypes](https://www.w3.org/TR/2004/REC-xmlschema-2-20041028/).

## XML contract and references

`onvif/Notification.*` holds the transport-independent model and serializer.
PullMessages adds its SOAP timing/envelope fields around the same notification
node used by `serialize_metadata()` under
`tt:MetadataStream/tt:Event/wsnt:NotificationMessage`. The metadata wrapper has
no SOAP envelope. Its default namespace bindings cover `tt`, `wsnt` and `tns1`;
callers can supply additional topic and structured-payload namespace bindings.
Event initialization also stores its configured bindings on the shared source;
the RTSP adapter captures those bindings before preparing its media instance.
XML escaping and structured ElementItem trees are preserved. An unset legacy
data_name no longer produces an unnamed SimpleItem.

PullMessages timing and limits use ONVIF Core 26.06 §9.1.2 and the pinned
Events WSDL. Topic selection and discovery use Core §§9.6.3 and 9.7.
Core §9.4.4 defines ItemFilter, §§9.3 and 9.8 define the producer and capabilities,
and §9.9 specifies the Events fault action and HTTP status. The
Events WSDL and its WS-BaseNotification, WS-Topics and WS-BaseFaults imports
define the SOAP operation and fault details. The June 2026 validation cache
pins the definitions used by the Recording Control event smoke test.
[Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf),
[Pinned Events WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/events/wsdl/event.wsdl),
[Metadata validation cache](../experiments/rtsp_metadata/README.md#pinned-contract),
[June 2026 cache](NVR_PROTOCOL.md),
[WS-Topics 1.3](https://docs.oasis-open.org/wsn/wsn-ws_topics-1.3-spec-os.htm),
[WS-BaseNotification 1.3](https://docs.oasis-open.org/wsn/wsn-ws_base_notification-1.3-spec-os.htm)

## Validation

In the documented development container run:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

The `SharedEvents` Boost suite covers independent PullPoint/metadata consumers,
unchanged generator deadlines, overflow/oversized messages, snapshots, message
limits, cancellation, subscription expiration, executor isolation, shared message
identity and escaped structured XML. CTest also writes representative metadata
and fault XML into its build fixture directory.

After [preparing the schema cache](../experiments/rtsp_metadata/README.md#reproduce-in-the-documented-linux-development-environment),
validate those artifacts offline:

```bash
docker run --rm --network none \
  -v "$(pwd)":/workspace:ro \
  -v osrv-dev-build:/workspace/build:ro \
  -v osrv-metadata-contract:/contract:ro \
  osrv-dev:latest \
  python3 unit_tests/validate_event_xml.py --contract /contract \
    --artifacts build/unit_tests/fixtures/build/unit_tests
```

The validator creates its own schema entry point importing the unmodified pinned
metadata, SOAP and resource-fault schemas. It validates typed fault details as
well as their envelopes.

Against a running source-built server with default event settings, disabled
authentication and a copied configuration, run:

```bash
python3 unit_tests/network_smoke.py
python3 unit_tests/event_delivery_smoke.py
python3 unit_tests/event_service_contract_smoke.py
```

With a copy configured for Basic Notification, run the contract smoke script
with `--callback-origin` set to the allowed local test listener, for example
`http://127.0.0.1:19081`. Use `--endpoint` for alternative HTTP/HTTPS listeners
and `--artifacts` to capture representative wire XML. To validate that XML with
the [June 2026 cache](NVR_PROTOCOL.md), add
`--release 26.06 --wire-artifacts /path/to/captured/xml` to the validator command
and point `--contract` at that cache.

Both scripts accept host/port options. The event script creates two subscriptions,
checks matching live notifications and independent unsubscribe, and removes its
subscriptions. The network script additionally exercises discovery and TCP/UDP
video/audio. LAN/Windows/VMS acceptance remains separate from container tests.

## Internal administration journal

`EventSource` can receive an optional `SystemJournal` at construction. Live
publications append a compact summary before external subscription enqueueing.
This internal sink has no `EventSubscription`, synchronization or transport
dependency; client snapshots are not republished into it. It cannot drain the
queues used by PullPoint or metadata. See [WebUI journal](WEB_UI.md#live-system-event-journal)
for bounds, retention gaps, cursors and tests. This adds an internal observation
path without changing the ONVIF contract described above.
