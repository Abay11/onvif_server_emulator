# Design

## Context

`RecordingArchive::ValidateJob` creates an auto Receiver with an empty URI. The Receiver worker starts a connection only when a URI is present and the mode permits it. The failing priority sequence activates that job before configuring its Receiver, so implicit mappings never acquire media and `JobStatus` reports Error.

The job-state notification builder reuses the SOAP state serializer. Its generic ElementItem helper uses the item name for the child QName as well. The event metadata already declares the `Information` item with the correct complex type.

## Goals / Non-Goals

Exercise receiver-backed recording through real RTSP ingest and compare externally reported state with archived coverage. The scope covers the Receiver client, Recording Control and the existing job-state property. Discovery and listener addressing continue to follow the deployment configuration.

## Decisions

### Initialize the auto-created Receiver in the job transaction

Derive the local target at the server boundary from the actual RTSP listen endpoint and the existing synthetic `/Live&HighStream` mount. Use loopback for a wildcard bind and the configured local address for a concrete bind. Supply this target to automatic creation with `AutoConnect` and direct interleaved RTSP/TCP. The configured local port avoids dependencies on NAT or advertised overrides. Reuse the default for auto-creation through both job configuration entry points. Persist the initial Receiver configuration and the job together. A subsequent `ConfigureReceiver` replaces that configuration through the existing transaction.

The Receiver worker should establish the RTSP session asynchronously and publish compatible media through its existing revision guard. Keep priority, fault and archive decisions based on observed media and existing track arbitration. Poll for readiness within the connection window in regression checks. Marking the job Active on SOAP success would create coverage without incoming media. Use the fixed live mount to keep source selection independent of the client catalog and exclude replay from the source path.

### Exercise Receiver-backed recording over IPv4

Configure the Receiver with a reachable IPv4 RTSP source before starting each lifecycle check. For reconfiguration, switch to a second stream with the same encoding and different media attributes. Verify the attributes on either side of the change in the archive.

### Accept scoped IPv6 link-local addresses for Receiver ingest

`CreateReceiver` and `ConfigureReceiver` accept a bracketed IPv6 link-local RTSP URI with a `%25` zone delimiter, such as `rtsp://[fe80::1234%2510]:8555/stream`. Accept an unbracketed IPv6 link-local literal followed by `%<numeric-zone>:<port>` as an emulator compatibility extension. Verify the IPv6 literal, zone syntax and port before storing the supplied value. Use the bracketed form for RTSP connections and for `tt:MediaUri` in `GetReceiver`, `GetReceivers`, and `CreateReceiver` responses. Normalize existing saved values during serialization so the returned URI can be submitted to `ConfigureReceiver` with the same address, scope, port, path, and query.

Resolve the zone in the Receiver worker's network namespace or use an explicit deployment mapping for a zone supplied by a different host. A Windows interface index can differ from its WSL or container counterpart. Commit valid configurations even if the source cannot be reached. Report an unresolved scope or failed connection through the existing Receiver connection state and failure event. Job state and archive coverage continue to depend on compatible media arriving. Use a reachable link-local source and the actual local interface index for the end-to-end check, and validate the unbracketed address form separately at the SOAP boundary.

### Give the property item and its payload independent names

Set the job-state item name to `Information` and its child QName to `tt:RecordingJobStateInformation`. Keep using the shared SOAP state serializer for the child contents and the shared notification path for initialization, synchronization and updates. Always supply the detail payload for this property, including when uniform track state makes it optional. Preserving the declaration lets existing subscribers match the item by name. Apply a QName assertion and validate the child contents against the pinned complex type, which is declared as a type in the XSD.

## Risks / Trade-offs

- Receiver startup is asynchronous. Bound readiness checks and require compatible received media before asserting that footage was added.
- A reconfiguration can race with the previous RTSP session. Preserve the revision check and assert that earlier callbacks cannot reopen footage or overwrite the new source attributes.
- Windows-to-WSL reachability depends on the network setup. Exercise the protocol in a controlled Linux network namespace and record Windows or LAN reachability separately where that deployment is available.

## Migration Plan

Persist the default for new auto-created Receivers using the existing archive format. Existing records retain their saved URI, including empty legacy URIs, which an operator can configure explicitly. If a local RTSP bind address or port changes, a persisted default can be updated through `ConfigureReceiver`. Document the local synthetic stream as the emulator's initial configuration policy and use the standard Receiver protocol for ingest.

## Protocol References

Use the repository's [June 2026 contract baseline](../../../docs/NVR_PROTOCOL.md), including imported schemas. The source documents and contract paths are:

- Recording Control 26.06 §§5.3.3, 5.13–5.19 and 5.29.1 for source references, priority, job state and its events. [Service specification](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf), [Recording WSDL](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/recording.wsdl)
- Receiver 26.06 §§5.1–5.4 and 5.6 for addressing, modes, faults and connection events. `ConfigureReceiver` uses `tt:ReceiverConfiguration`, whose `MediaUri` is `xs:anyURI`. [Service specification](https://www.onvif.org/specs/2606/ONVIF-Receiver-Service-Spec-v2606.pdf), [Receiver WSDL](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/receiver.wsdl)
- RFC 3986 §3.2.2 for bracketed IPv6 literals in URI authorities and RFC 4007 §11 for scoped address notation and local zone identifiers. [RFC 3986](https://www.rfc-editor.org/rfc/rfc3986.html#section-3.2.2), [RFC 4007](https://www.rfc-editor.org/rfc/rfc4007.html#section-11)
- The June 2026 Event WSDL and common ONVIF types for PullPoint delivery and job-state fields. [Event WSDL](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/events/wsdl/event.wsdl), [ONVIF types XSD](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd)
