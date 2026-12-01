# Tasks

## 1. Audio model and catalog

- [x] 1.1 Add a shared forward audio format table and stable token-to-variant mapping. Test all ten tuples, legacy aliases, separate G.726 tokens with identical SOAP Encoding, invalid settings, and rename independence.
- [x] 1.2 Resolve physical source and encoder attachments against the channel catalog and compute affected profiles and use counts. Test distinct sources on one channel, shared encoders, independent profiles, cross-channel conflicts, incomplete pairs and audio-only profiles.
- [x] 1.3 Add serialized encoder edits and profile attachment replacements to the profile manager and existing atomic configuration save path. Test persisted reload, pending topology merge, removed or incompatible saved tokens, concurrent changes and failed writes using copied fixtures.
- [x] 1.4 Update bundled catalogs, JSON validation and configuration documentation for canonical encoder entries and derived options. Validate bundled files and compatible legacy fixtures and verify stable identities after reload.

## 2. Live RTSP audio

- [x] 2.1 Build the forward branches in `RtspServer.cpp` from resolved source and mode. Verify the installed GStreamer encoder/payloader behavior in the documented development image. Check all modes against known packing vectors and independent decoding, covering the negotiated caps, RTP timestamp clock and cross-octet samples at 24 and 40 kbps.
- [x] 2.2 Pass effective audio from the profile refresh path into the live factory and key renewals to effective changes. Add streaming checks for distinct inputs, audio-only and video-only profiles, metadata disabled, and G.726 dynamic payload assignments without collisions.
- [x] 2.3 Implement scoped mount replacement and stale-session cleanup on the RTSP context. Test two affected profiles on a shared encoder, unrelated sessions on the same connection or video producer, DESCRIBE/SETUP races, reconnect to the same URI, no-op updates, failure paths and resource release. Document client reconnection, RTP packing, and manual alias scope in the RTSP and NVR docs.

## 3. ONVIF Media and Media2

- [x] 3.1 Implement and register both services' SetAudioSourceConfiguration and SetAudioEncoderConfiguration in their proper namespaces and access classes. Schema-check representative requests and responses with the pinned WSDL/XSD and test source changes, bitrate and rename within each variant, rejection of incompatible encodings, ForcePersistence and fault behavior.
- [x] 3.2 Use shared state for the service-specific single/list/compatible configuration and profile serializers. Test Media-to-Media2 and Media2-to-Media readback for shared and independent configurations, correct operation filters, schema order, and read-only identity and use count.
- [x] 3.3 Derive both services' source and encoder options from ownership and the same format validation as Set. Check omitted, single and combined selectors, video-only channels, unknown tokens, schema-valid no-match responses or faults, and acceptance of all token-scoped tuples. Document variant selection by token, the limits of standard Options and the pinned protocol references in `docs/NVR_PROTOCOL.md`.
- [x] 3.4 Register or update the standard profile attachment operations for each service. Test switching a playing profile between the two G.726 tokens with cross-service readback, preserved associations on sibling profiles, and rejection of cross-channel tokens.

## 4. WebUI live audio controls

- [x] 4.1 Add an authenticated active audio read/update path over the shared catalog, including revision checks. Test session authorization, success, stale and invalid requests, write failure, preserved topology drafts and readback after SOAP writes.
- [x] 4.2 Render the compatible encoder dropdown and current bitrate per live profile on NVR Channels, show affected profiles for a shared bitrate edit, and report success or failure without a server restart. Verify the selection and validation in the browser or equivalent WebUI smoke test, including preserved drafts on failure and sidebar navigation. Document the live selector and the topology save workflow in the existing WebUI configuration guide.

## 5. End-to-end verification

- [x] 5.1 Build the affected targets from WSL using the `BUILD.md` Docker `dev` workflow, enable `ENABLE_UNIT_TESTS`, and run `ctest --test-dir build --output-on-failure`. Record the commands, Docker context and any environment limits.
- [x] 5.2 Run `python3 unit_tests/network_smoke.py` and the forward-audio integration checks against a running build with copied configurations. Exercise all ten modes through SOAP-to-SDP/RTP, both G.726 packings with independent decoding, a WebUI codec change, distinguishable audio inputs on at least two channels, shared and independent encoder tokens, re-negotiation over RTSP/TCP and UDP, and the enabled HTTP/HTTPS tunnel paths. Recheck tagged audio backchannel, metadata, video sharing and replay.
