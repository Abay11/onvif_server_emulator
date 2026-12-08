# Design

## Context

`CreatePullPointSubscriptionHandler` currently creates an unfiltered subscription. `PullPoint` subscribes to `EventSource` during construction, and `EventSource` immediately enqueues property snapshots. Live publication and later synchronization also enqueue directly. Applying a filter only during serialization would let unrelated messages use queue capacity and wake pending pulls.

`RecordingArchive::Changes` already detects direct and implicit track lifecycle changes, configuration differences, and job state transitions. `Save` publishes after committing, and `RecordingEvents.cpp` uses that observer to publish to the shared source. Its three configuration serializers use the same `tt:Configuration` child while advertising three distinct schema types.

The supplied `events.xml` contains 11 failed cases and three passing topic-description cases. The report shows the following.

| Cases | Observed behavior |
| --- | --- |
| 5-1-3 and 5-1-4 | Recording and track configuration events arrive with `tt:Configuration` where the payload QName is expected to identify the configuration type. |
| 5-1-6, 5-1-10, 5-1-11, 5-1-15, 5-1-16 and 5-1-17 | Exact filters admit motion, audio, job state or other lifecycle topics. The recording deletion case exhausts the shown pulls before reaching `DeleteRecording`. |
| 5-1-18 and 5-1-19 | A `JobState` subscription receives unrelated initial state or a transient job configuration event. The report includes valid `Initialized` and `Changed` job state messages. |
| 5-1-20 | The job changes from Active to Idle. Four single-message pulls return initial states from other topics. The trace ends before showing the queued result of the job update, so delivery and payload both need an end-to-end assertion. |
| 5-1-8, 5-1-9 and 5-1-14 | Topic descriptions for track creation, track deletion and track-data deletion pass. |

## Goals / Non-Goals

**Goals**

- Use one subscription-specific selection rule for live notifications and every property snapshot.
- Preserve the archive commit boundary and existing per-track lifecycle event generation.
- Bind configuration payload QNames and types to the existing Recording Control serializers.

**Non-Goals**

- Changes to optional message-content filtering, WS-BaseNotification push subscriptions, lease timing, recording retention or RTSP metadata selection.

## Decisions

1. **Compile the filter at the Events request boundary.** Parse `tev:Filter` and `wsnt:TopicExpression` with the namespace mappings in scope on the expression element. Compare expanded root QNames and path segments. Reuse the topic parsing and matching logic in `utility/MetadataConfiguration.cpp` where compatible with Core §9.6.3, extracting topic logic independently of metadata settings if needed. Keep the Events WSDL validation and fault mapping at the Event service boundary. Use `TopicExpressionDialectUnknownFault`, `InvalidTopicExpressionFault` and `TopicNotSupportedFault` for their respective conditions, and map unsupported filter content to the applicable WSDL filter fault. Determine supported topic paths from the Event service's actual available topics, including configured generators and registered recording topics. Derive discovery's dialect list from the accepted dialects. The optional content-filter field advertises a single empty URI under Core §9.7. Apply the same advertised dialect fields to configured static responses while preserving their topic descriptions.

2. **Install the matcher when the subscription is created.** Pass the immutable predicate from the handler through `NotificationsManager` and `PullPoint` to the shared event subscription before the initial snapshot. Apply it on the event worker before enqueuing live notifications or synchronization messages. A filtered-out message leaves the queue and pending wait untouched and counts as skipped during synchronization. The shared source retains default accept-all subscriptions for other consumers. Applying filtering only to SOAP output would leave queue capacity and loss accounting incorrect.

3. **Keep the archive as the source of event data.** In `RecordingEvents.cpp`, pair the three configuration event descriptions with the corresponding typed child QName. Keep `Configuration` as the item name and use the existing configuration serializers for child fields and order. The shared ONVIF types and the lax `tt:ElementItem` wildcard require explicit QName assertions as well as schema checks. Obtain payload contents from the committed snapshot already carried by the archive change. Verify the mode-changing job update through both filtered subscriptions. A real mode change can emit both topics, while an equivalent configuration retry leaves the configuration topic quiet.

## Protocol References

- Recording Control 26.06 §§5.4–5.19 and 5.29 specify mutations and notification descriptions. [Recording Control 26.06](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf)
- Core 26.06 §§9.3–9.7 specify the PullPoint lifecycle, property synchronization, Concrete and ConcreteSet expressions, and dialect discovery. [Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf)
- Use the June 2026 bundle for operation namespaces, actions, SOAP fault definitions, and the payload types and wildcard rules. The WSDLs use the `ver10` wire namespaces. Resolve their WS-BaseNotification and WS-Topics imports using the project's pinned contract cache. [Recording WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/recording.wsdl), [Events WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/events/wsdl/event.wsdl), [ONVIF types XSD](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd)

## Risks / Trade-offs

- A topic filter can be syntactically valid yet select no supported topic. Test that separately from a malformed expression, including namespace aliases and same-local-name topics in different namespaces.
- Serialized event order and queue behavior are easy to miss in a payload-only test. Exercise simultaneous subscribers with small pull limits, unrelated traffic and explicit synchronization.
- The lax event XML container can accept an incorrectly named payload. Assert child QName and cardinality, then validate the contents against the pinned named type using a local test schema wrapper if needed.

## Migration Plan

Deploy the updated service with the existing archive and configuration. New subscriptions apply the requested topic filters and discovery reports the implemented dialects. Existing subscriptions are process-local and clients recreate them after a service restart. Rollback uses the prior executable with the same archive.
