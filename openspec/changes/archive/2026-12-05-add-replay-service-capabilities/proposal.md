# Proposal

## Why

ONVIF clients can discover Replay Control and obtain replay URIs, but the Replay endpoint has no handler for `GetServiceCapabilities`. Clients need this operation to determine which replay features the emulator supports before opening an RTSP session.

## What Changes

- Accept empty SOAP 1.2 `GetServiceCapabilities` requests at the configured Replay Control endpoint without credentials.
- Return the replay capabilities supported by the emulator, including interleaved RTP over RTSP/TCP and the absence of reverse playback.
- Include the same Replay capabilities in Device `GetServices` when the client requests capability details.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-embedded-recording` gains requirements for discovering Replay Control capabilities directly and through Device `GetServices`.

## Impact

This affects the Replay and Device SOAP responses and their contract tests. The shipped configuration already declares the Replay endpoint and namespace. The operation follows [Replay Control 21.12 §5.5](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf) and the discovery behavior follows [Core 26.06 §8.1.2.2](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf).
