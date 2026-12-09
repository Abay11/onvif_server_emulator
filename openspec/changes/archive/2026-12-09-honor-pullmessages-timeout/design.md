# Design

## Context

The Event dispatcher reads the SOAP timeout field and passes the configured integer seconds to `NotificationsManager`. The PullPoint uses an Asio timer on the event worker, and the subscription queue already retains messages left over after applying the response limit. The current lease covers a pending pull and is renewed when the response is ready.

## Goals / Non-Goals

**Goals**

- Validate the request at the SOAP boundary and carry the parsed duration through the existing wait and lease handling.
- Cover queued, in-flight, and expired pulls through the Event endpoint, including the Recording Control polling pattern.

**Non-Goals**

- Recording job arbitration, state aggregation, notification serialization, and topic filtering are outside this change's scope.

## Decisions

1. **Parse and validate before touching the subscription.** Parse the Events WSDL's required `Timeout` as a fixed XML Schema duration using checked numeric conversion. Keep fractional precision through the timer. Distinguish invalid or calendar-dependent input from a valid fixed value above the maximum. Reuse duration parsing logic where practical. The existing Replay parser combines duration syntax with whole-second Replay limits, so any shared extraction must preserve Replay's existing contract.
2. **Use a 60-second protocol limit.** ONVIF Core §9.1.2 requires support for at least one minute. A fixed `PT60S` ceiling supports that range on every listener and avoids prolonging existing subscription lifetimes. Retaining the configured fixed wait would still ignore the client's deadline. Serialize an over-limit fault with the Event namespace's `PullMessagesFaultResponse` and both supported limits. The existing PullPoint queue capacity is 256 notifications, also subject to its byte budget. Use the same capacity source for the fault and batch handling.
3. **Keep one pending response on the event worker.** Pass the validated duration to the existing monotonic timer and use that duration when extending the pending pull's lease. Check for an already pending pull before mutating the lease. Let readiness and expiry use the existing single completion path. For a zero wait, serve the queued batch immediately. Renew the 60-second lease after completion and report that expiration in `TerminationTime`, including for empty responses.
4. **Read legacy configuration without applying it to waits.** Keep accepting the two old configuration keys and make the deprecated timeout optional. Update the shipped configuration, schema descriptions, and administration status to report the effective maximum. A compatibility switch that forces a fixed wait would make behavior depend on stale configuration, including the shipped `IgnoreClientsTimeout=true` value.

The contract references are [ONVIF Core 26.06 §§9.1.1–9.1.2](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf#page=91), the [Events WSDL and its schema imports at the pinned release commit](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/events/wsdl/event.wsdl), and [Recording Control 26.06 §5.29.1](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf#page=28).

## Risks / Trade-offs

- SOAP duration edge cases can overflow conversion or be rounded to an accepted boundary. Validate the full lexical form and compare the requested value to the ceiling before narrowing to timer precision.
- Fixed elapsed seconds have a defined deadline. Calendar durations with nonzero years or months are deliberately unsupported because they require a calendar reference.
- An event arriving near expiry can race with the timer. Preserve serialized completion, queue ownership, and one SOAP response per call.
- Wall-clock timing checks can be noisy in containers. Measure wait time with a monotonic client clock, use a filtered empty subscription, and allow scheduling and transport tolerance small enough to distinguish 20 seconds from a legacy wait.

## Migration Plan

Deploy with existing `event.config` files or the updated example. Clients that used the old configured wait should send their desired supported duration in each request. Preserve saved configuration files when rolling back to a version that still requires the legacy `Timeout` key.
