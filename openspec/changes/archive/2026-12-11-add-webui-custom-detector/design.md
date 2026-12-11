# Design

## Context

`web/DetectorUi.cpp` and the embedded Detectors page already provide administrator-only detector settings and manual runs. The settings editor checks and persists `event.config`. `EventSource` runs generator operations on its event worker and publishes notifications to PullPoint, RTSP metadata, and the journal. `NotificationMessage` already carries multiple Source and Data items and internal routing identities. Additional topic descriptions and the PullPoint supported topic list are currently assembled at startup. The configured-file discovery path parses and augments a separate XML tree.

## Goals / Non-Goals

- Use one validated definition for persisted settings, topic discovery, and the generated message.
- Use the existing administrator API boundary and event worker. Existing ONVIF Events operations are the client interface.
- The simulation covers transient events with scalar items. Image processing, scene metadata, property events, and Analytics SOAP rule creation are outside the feature scope.

## Decisions

### Configuration and activation

Store an optional `CustomDetectors` collection in `event.config` with stable detector IDs, editable display and topic settings, ordered source and data field lists, and the existing enablement, automatic, and interval controls. Extend `schemas/event.schema.json` and the existing full-document save gate. Keep the existing event configuration revision and external-edit check shared with built-in controls. Validate and prepare the complete candidate before persistence. After a successful atomic save, apply the prepared catalog and timer changes on the event worker before returning success. Serialize edits with manual runs and timer updates. Publish an immutable catalog snapshot for discovery and subscription validation so concurrent readers each observe one committed version. A failed save keeps the previous catalog, schedules, and file.

Load the collection at startup through the same structural and semantic validation path. Surface persisted unresolved bindings in the UI and suppress their generation so deleting a referenced instance does not prevent server startup. Use the existing administrator session, JSON request protections, and validation presentation. Reuse Detectors page draft tracking, including navigation confirmation and preservation on a failed or stale save.

### Source bindings and routing

Populate choices from the active channel topology, source catalog, and analytics rule snapshots. Return labels alongside stable keys. Bind video sources by token, analytics configurations by token with their channel context, and rules by configuration token and rule name with source context. Rules can share a name across configurations, and a configuration may be compatible with more than one source. Require an unambiguous channel selection when necessary and reject mutually inconsistent bindings.

Use the actual identity value in the notification. Fixed text, channel identifiers without a reference token, and rule names use `xs:string`. ONVIF reference tokens use `tt:ReferenceToken`. Re-resolve references against current inventory before generating, including after rule deletion or reassignment via SOAP. Use the resulting source and configuration for existing RTSP routing and keep literal values independent of that routing. Expose unresolved bindings in the editor and return an actionable error on manual run. Keep their saved definitions discoverable so administrators can repair them.

### Values and delivery

Use a typed representation after validation and the same XSD type map for event descriptions and serialization. Parse `xs:int` as signed 32-bit and `xs:double` as finite, with locale-independent output and enough precision to round-trip. Finite doubles are the simulator's supported subset of `xs:double`. Use inclusive numeric bounds and handle equal bounds directly. Sample each randomized field at publication. Sample booleans and strings from their configured nonempty sets. Validate XML characters and preserve string content through attribute escaping, including whitespace that XML parsers otherwise normalize. Keep user-defined item names as local names in the editor and qualify them with the custom namespace on the wire.

Run manual and timer generation through the same producer. Use the event worker's lifecycle and timer conventions, including callback cancellation or invalidation on replacement and removal. Default new detectors to automatic generation off and use the existing interval limits. Emit one notification with event UTC and no `PropertyOperation`. Keep already queued events subject to the existing delivery behavior.

### Topic paths, discovery, and filtering

Use a dedicated emulator namespace such as `urn:onvif-server-emulator:custom-events` with a stable server-assigned prefix such as `custom`. Register it before creating consumers, including RTSP, so topic expressions and custom field QNames resolve in every output. For an existing foreign branch, e.g. `tns1:RuleEngine`, emit `tns1:RuleEngine/custom:MyAlarm` with the last segment as a WS-Topics extension root. Enforce uniqueness of extension root QNames in their namespace. Within a custom branch, e.g. `custom:Lab/Bench`, the event is an ordinary child with an unqualified local name. Treat unprefixed manual parent paths as custom paths and show their canonical form. A manually entered foreign path must resolve to an available extendable branch, with no namespace cycle or final parent.

Use the active topic inventory to populate the picker and check paths. Merge custom descriptions into both generated and configured-file responses by namespace URI and node name, preserving siblings and existing message descriptions. Create a namespace-aware topic-tree merge where necessary since the existing serializer uses property-tree path separators that can collide with legal NCNames containing dots. Structural ancestors remain in the tree when descendants need them. Add `wstop:topic="true"` and a transient `tt:MessageDescription` on each custom event node. Insert the custom `TopicNamespaceLocation` in WSDL order and serve the corresponding WS-Topics namespace definition from the advertised HTTP base address using the same snapshot. Set `wsnt:FixedTopicSet` to false for both response modes, including an empty detector catalog, because topics can be added during operation.

Use the same committed custom topic paths in subscription validation. Keep the existing fault behavior for malformed filters and filters matching no supported topic at creation. Use namespace-resolved filters on delivery so an existing applicable subtree subscription can receive a new descendant and an exact subscription never follows a renamed topic automatically. Reuse the metadata path's existing topic and source filtering.

### Protocol references

The contract is ONVIF Core 26.06 §§9.4 and 9.6–9.7, the Events WSDL and compatible ONVIF types XSD from the pinned June 2026 set, their WS-BaseNotification and WS-Topics 1.3 imports, and XML Schema Datatypes Second Edition. Use the pinned cache for schema checks and separate semantic assertions for topic QNames, source identities, and item values. The feature links to the protocol documents and introduces no copies of third-party definitions. [ONVIF Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf), [Events WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/events/wsdl/event.wsdl), [ONVIF types XSD](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd), [WS-Topics 1.3](https://docs.oasis-open.org/wsn/wsn-ws_topics-1.3-spec-os.htm), [WS-BaseNotification 1.3](https://docs.oasis-open.org/wsn/wsn-ws_base_notification-1.3-spec-os.htm), [XML Schema Datatypes](https://www.w3.org/TR/2004/REC-xmlschema-2-20041028/).

## Risks / Trade-offs

- Discovery and notifications can diverge during an edit. Use the same prepared definition and test edit, deletion, and timer shutdown while PullPoint subscriptions are active.
- Prefix collisions in configured response files can change the meaning of advertised names. Resolve names in their XML scope, bind custom QNames deliberately, and exercise alternate prefixes and default namespaces in tests.
- A configured interval and multiple fields can increase event traffic. Retain the existing interval and request body limits and apply the existing bounded delivery queues.

## Migration Plan

Existing configurations load with an empty collection. Saving a custom detector requires a writable configuration mount, as existing detector settings do. Before downgrading to a version whose event schema lacks the collection, back up the definitions and remove the optional collection from `event.config`.
