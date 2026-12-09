# Proposal

## Why

The Recording Control device test polls a PullPoint with `Timeout=PT20S` and `MessageLimit=1`. A local SOAP check verified delivery of Active, PartiallyActive, and Idle job-state changes, but an empty pull took 22 seconds with a configured 22-second wait. The shipped configuration uses 60 seconds.

## What Changes

- Honor the request's `xs:duration` for each `PullMessages` call. Return matching events as they become available and return an empty response when the requested wait expires.
- Support waits through 60 seconds and return the Events WSDL limit fault for requests above that maximum.
- **BREAKING** for deployments that relied on a forced server-side wait. Saved `PullPoint.Timeout` and `IgnoreClientsTimeout` values remain readable for configuration compatibility. The request controls the wait.
- Verify that repeated single-message pulls still deliver the committed recording job-state change with the expected token, timestamp, and typed payload.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains requirements for request-controlled PullPoint waits and a regression scenario for the Recording Control test sequence.

## Impact

The Event SOAP dispatcher, PullPoint wait and lease handling, Event configuration and status descriptions, and SOAP regression tests are affected. The protocol baseline is ONVIF Core and Events 26.06 and Recording Control Device Test Specification 26.06, Annex A.62. [Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf#page=92) · [Recording Control device tests 26.06](https://www.onvif.org/wp-content/uploads/2026/07/ONVIF_Recording_Control_Device_Test_Specification_26.06.pdf#page=323)
