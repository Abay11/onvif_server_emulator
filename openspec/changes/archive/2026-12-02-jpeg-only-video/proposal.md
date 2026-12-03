# Proposal

## Why

Live streams, replay, and ONVIF encoder configuration need a single video format. JPEG over RTP gives clients one consistent contract across these entry points and removes the build-specific video paths.

## What Changes

- Make baseline JPEG the sole video encoding for synthetic live streams, file-backed streams, and replay.
- **BREAKING** Remove H.264 pipelines, encoder settings, and the optional x264 build mode. File streaming accepts JPEG stills and numbered JPEG sequences.
- Update Media, Media2, and recording video descriptions and options to reflect the effective JPEG streams. Requests for unavailable encoder settings receive the applicable ONVIF fault.
- Convert bundled profiles and schemas to JPEG. Provide a documented upgrade path for saved configurations and archive metadata that preserves tokens and associations.
- Remove the GitHub Actions workflow that builds and publishes binary container images. Build the container image locally from source.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-live-streaming`: Deliver JPEG video over RTP at live profile and manual URIs, with shared encoding for equivalent synthetic streams.
- `nvr-channel-configuration`: Use JPEG encoder settings consistently in configuration files, administration, Media, and Media2.
- `nvr-embedded-recording`: Report and deliver JPEG video for simulated recordings while preserving archive identities and intervals.

## Impact

Affects RTSP pipelines, Media and Media2 SOAP handlers, recording and replay video descriptors, profile configuration and validation, local build options, GitHub Actions, documentation, and protocol tests. Clients need JPEG-over-RTP support for video.
