# Proposal

## Why

Recording Control integration checks exposed an unusable default for automatically created Receivers and a wrong XML payload name in job-state events. Five Receiver lifecycle checks stopped during source configuration, leaving start, stop and reconfiguration behavior unverified.

`ConfigureReceiver` rejected an unbracketed IPv6 link-local RTSP address with a numeric zone identifier, preventing the Receiver from attempting to connect to the recording source. Returning the unbracketed address in `tt:MediaUri` also caused URI validation failures in SOAP clients.

## What Changes

- Give newly auto-created Receivers a default synthetic live RTSP source under the emulator's control. Verify that media arrival, per-track priority, preemption and recovery determine the reported job state and archived intervals.
- Exercise the five interrupted Receiver lifecycle checks with a reachable IPv4 RTSP source.
- Accept bracketed IPv6 link-local RTSP URIs with a `%25` zone delimiter and accept equivalent unbracketed addresses for compatibility. Return the bracketed URI in Receiver configuration responses. Verify that a reachable source starts recording and produces the job-state notification over PullPoint.
- Serialize the job-state event with one `tt:ElementItem` named `Information` containing a `tt:RecordingJobStateInformation` payload. Verify discovery, subscription snapshots, and start, stop and deletion notifications.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` covers the default Receiver source, Receiver-backed recording behavior and job-state notifications.

## Impact

Recording Control and Receiver SOAP responses, the archive's Receiver and track state, and Event service delivery. Implementation will update the recording regression checks and the NVR recording documentation.
