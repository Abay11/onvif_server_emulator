# Proposal

## Why

PullPoint accepts recording topic filters but delivers unrelated notifications, which can consume the pull limit before the requested recording event is delivered. Configuration notifications also serialize their structured payload under a generic element name that conflicts with the advertised configuration type and the expected payload QName.

## What Changes

- Apply each PullPoint topic filter to live notifications, initial property state and resynchronization before enqueueing. Support the mandatory Concrete and ConcreteSet dialects and return the Events SOAP faults for invalid filters.
- Align advertised PullPoint filter dialects with implemented behavior. Message-content filtering is optional and is outside this change.
- Serialize recording, track and job configuration events using their respective ONVIF payload QNames and committed values. Preserve distinct notifications for job configuration and job state when a mutation changes both.
- Verify direct and implicit recording and track lifecycle notifications, filtered job-state initialization and changes, and job configuration delivery after an actual change.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` — Define the wire format and delivery of Recording Control notifications through filtered PullPoint subscriptions.

## Impact

Affects the Events SOAP dispatcher, PullPoint subscription queues, the shared event source and Recording Control notification serialization. Recording Control mutations and archive persistence supply the committed event data. Existing metadata filters and consumers continue to use their own configuration.
