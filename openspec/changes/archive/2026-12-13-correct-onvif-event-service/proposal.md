# Proposal

## Why

The December 11 event report records 16 failures across 25 scenarios. The service omits Events capability discovery and ItemFilter, ignores explicit PullPoint lifetimes, returns a different WS-Addressing fault action after unsubscribe, and has no Basic Notification producer. Five failures occur during topic selection or request construction and need to be rerun with topics advertised by the running emulator.

## What Changes

- Implement Events `GetServiceCapabilities` and use the same capabilities in Device `GetServices` when `IncludeCapability=true`. Advertise and enforce the supported concurrent PullPoint limit.
- Honor relative and absolute UTC termination times on subscription creation and renewal. Align subscription faults with the Events SOAP contract.
- Implement ONVIF ItemFilter and advertise it in both event-property response modes. Verify exact topics, alternatives, subtrees, and synchronization using the live topic catalog.
- Add an opt-in WS-BaseNotification producer with `Subscribe`, `Notify`, and subscription management. Verify request dispatch and outgoing notifications across equivalent XML namespace bindings. Report zero notification producers while the feature is disabled.

## Capabilities

### New Capabilities

- `onvif-event-service` covers Events capability discovery, PullPoint subscription lifecycle, filters and faults, and Basic Notification delivery.

### Modified Capabilities

## Impact

The changes affect the Event dispatcher, PullPoint manager, shared event queues, Device capability serialization, and optional notification delivery. Validation covers both HTTP and HTTPS listener paths and uses representative client and callback exchanges. Existing custom-topic and device-I/O requirements continue to apply. See [design.md](design.md) for the report findings and protocol references.
