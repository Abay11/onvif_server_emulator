# Proposal

## Why

Live RTSP builds an audio branch from parts of the configured encoder, while the advertised ONVIF options and the profile's audio source can diverge from the stream. Camera and multichannel NVR users need a working path from changing an audio setting to receiving the corresponding SDP and decodable RTP.

## What Changes

- Resolve forward audio from each profile's attached AudioSource and AudioEncoder configurations.
- Support PCMU and PCMA at 64 kbps, and G.726 at 16, 24, 32, and 40 kbps in both RFC 3551 and AAL2 packing. SDP identifies the actual encoding and packing.
- Expose RFC 3551 G.726 and G.726 AAL2 as separately named, tokenized audio encoder configurations in each audio-enabled channel. Media and Media2 both use `Encoding=G726` and select the configuration through their standard profile attachment operations. Implement audio source and encoder setters, getters, and options against the same active catalog.
- Add a live audio codec selector to NVR Channels in the WebUI. Switch the selected profile to the requested compatible encoder without restarting the emulator. Show the profiles that would be affected by an edit to a shared encoder.
- End affected live RTSP sessions when their effective forward audio changes. Clients can negotiate the new SDP using the same profile URI.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-channel-configuration` covers shared audio configuration, channel-compatible options, and live audio editing in the WebUI.
- `nvr-live-streaming` covers effective forward audio, SDP and RTP agreement, and scoped session renewal.

## Impact

Media and Media2 SOAP handlers and serializers, the channel catalog and profile manager, the GStreamer live RTSP factories, and the NVR Channels page and configuration API. Existing audio backchannel negotiation and recording/replay behavior retain their existing contract.
