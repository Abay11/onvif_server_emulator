# Proposal

## Why

The emulator can send audio to ONVIF clients but cannot receive talkback audio. A configurable ONVIF audio backchannel will let users listen to incoming audio or capture it for repeatable client tests, including tests with multiple NVR channels.

## What Changes

- Accept client audio on eligible live profiles through ONVIF RTSP backchannel negotiation. Advertise PCMA, PCMU, and G.726 at 16, 24, 32, and 40 kbps together in the first successful backchannel SDP response.
- Add an Audio Output settings section per NVR channel. Route audio to the host default playback device or to a file in MP3, raw PCM, or WAV format.
- Ship explicit AudioOutput and AudioDecoder catalogs in `channels.config` and `media_profiles.config`. Enable both bundled live profiles for WAV capture in `/tmp` on first startup.
- Expose channel-owned audio output and decoder configurations, options, and profile associations through Media and Media2. Report matching audio output inventory and capabilities through Device and DeviceIO.
- Support concurrent talkback on different NVR channels with independent routing and recording lifecycles.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `nvr-live-streaming` gains RTSP audio backchannel negotiation, decoding, and destination handling.
- `nvr-channel-configuration` gains per-channel settings, output and decoder inventory, and SOAP profile configuration.

## Impact

- RTSP live profile factories and session lifecycle in `RtspServer.*` and `rtsp/`.
- Channel topology, media profile persistence, Media, Media2, Device, and DeviceIO.
- The `channels.config` and `media_profiles.config` schemas and bundled settings, configuration editor, fixtures, and deployment documentation.
- GStreamer receive, playback, and file encoding plugins in the documented Linux and WSL2 development and runtime environments.
