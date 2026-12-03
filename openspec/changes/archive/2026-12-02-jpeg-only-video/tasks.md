# Tasks

## 1. JPEG configuration and upgrade

- [x] 1.1 Make both video encoder catalogs, the JSON schema, topology validation, fixtures, and administration forms use JPEG resolution, frame rate, and quality. Test equivalent catalog entries and rejection of unsupported settings without a partial save.
- [x] 1.2 Document and exercise offline conversion on a copy of the bundled and representative older configurations, including archived source video snapshots. Verify that valid values, tokens, associations, and UTC intervals survive, and incompatible dimensions receive an actionable validation error.

## 2. Live streaming and Replay

- [x] 2.1 Use explicit JPEG encoding and payloading for profile streams and manual aliases. Test JPEG SDP and decodable RTP with different resolutions and track combinations. Verify that equivalent synthetic profiles share one producer and that disconnecting one leaves the other playing.
- [x] 2.2 Restrict video file input to a JPEG still or numbered sequence. Test both supported forms and rejection of an unsupported file even when its decoder is installed. Document supported inputs and profile resolution limits.
- [x] 2.3 Use JPEG for simulated replay and for encoding descriptions where Recording or Search exposes them. Test Replay SDP, decoded video, ONVIF timestamps, intervals, and gaps before and after restart with a converted archive.
- [x] 2.4 Remove the H.264 compile switch, explicit x264 plugin install, Docker and Compose build arguments, and runtime video codec branches. Update build instructions and verify that a local runtime can serve live and replay JPEG with the x264 GStreamer element unavailable.
- [x] 2.5 Remove `.github/workflows/docker-publish.yml`. Verify that no GitHub Actions workflow builds or publishes emulator container images.
- [x] 2.6 Update `README.md`, `BUILD.md`, `docs/WSL2.md`, and related deployment guides to document JPEG-only builds from a local checkout. Remove instructions and links for pulling or running prebuilt emulator images. Check the remaining links and verify the documented local build and launch commands for CMake, Docker, and Docker Compose.

## 3. ONVIF encoder contract

- [x] 3.1 Update Media and Media2 profile and encoder reads, compatible configuration queries, and encoder options to use effective JPEG settings and service-specific selectors. Validate representative requests and responses with the pinned WSDL and imported schemas, and compare the reported encoding and resolution with negotiated and decoded video.
- [x] 3.2 Replace silent acceptance of unavailable encoder updates with the applicable SOAP faults. Test an unsupported encoding or field, unknown or incompatible selectors, and access checks. Verify that rejected writes preserve saved settings, active profiles, and the RTP format.
- [x] 3.3 Review Device and WS-Discovery scopes and capabilities that depend on the video format. Test that advertised entries agree with the supported service behavior, and document the JPEG-over-RTP client requirement.

## 4. Integration verification

- [x] 4.1 Run the documented WSL2 development build and CTest. Run `unit_tests/network_smoke.py` and the RTSP HTTP/HTTPS live and replay checks against the source-built server. Confirm JPEG RTP over UDP and TCP and preserve the applicable audio, metadata, backchannel, and replay checks.
