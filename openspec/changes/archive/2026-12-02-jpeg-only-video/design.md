# Design

## Context

The working tree has a JPEG default and an optional H.264 path in CMake, the local container build, live RTSP, and replay. The on-disk catalogs still describe H.264. Media and Media2 project the build's encoding into responses, and Media2 has a video encoder setter stub. The archive persists a snapshot of its source video configuration alongside recording identities and intervals. See [proposal.md](proposal.md).

## Goals / Non-Goals

**Goals**

- Derive SOAP descriptions, validation, and RTP video from the same effective JPEG settings.
- Preserve profile and recording identity through the transition.
- Keep the existing transport, audio, metadata, discovery, and access-control behavior wherever compatible with the JPEG-only contract.

**Non-Goals**

- Additional video formats, new RTP transports, or a bitrate-control algorithm.
- General redesign of profile management or the scope of writable video settings.

## Decisions

1. **Use a single explicit JPEG pipeline.** In `RtspServer.cpp` and `rtsp/ArchiveReplay.cpp`, use baseline `jpegenc` and `rtpjpegpay` for video, retaining existing profile routing, recording clocks, and RTP track composition. Use `jpegdec` for configured JPEG inputs. Generic decoder discovery could accept unrelated input formats. Share live encoders by effective input, resolution, frame rate, and JPEG quality. Drop the x264 build switch, explicit plugin installation, and runtime selection branches.
2. **Make JPEG settings authoritative in storage and validation.** Update both video catalog shapes, the schema, bundled examples, and the administration editor together. JPEG uses frame rate, resolution, and quality. Remove inter-frame codec fields from the active model. Keep the existing RTP/JPEG dimension limit of 2040 pixels and use multiples of eight for profile dimensions. Surface unsupported values at validation time. Bitrate varies by image and is not a configurable JPEG limit.
3. **Project the same settings through each ONVIF contract.** Audit Media `GetProfile`, `GetProfiles`, video encoder configuration reads, compatible configurations, and encoder options, plus their Media2 equivalents. Handle configuration and profile selectors with the appropriate channel scope and access level. Use Media's `JPEG` options structure and Media2's JPEG option entry. Keep required range elements schema-valid and grounded in available settings. Omit optional rate-control and codec-specific fields when inapplicable. The Media2 setter currently acknowledges requests without applying them. Return the applicable ONVIF fault for unsupported updates, including attempts to select another codec, and retain the operation's authorization rules. Check video descriptors exposed by Recording and Search as well as Replay SDP. Review Device and discovery scopes for profile or capability claims affected by the new video format.
4. **Convert stored data outside the streaming path.** Document an offline conversion on a backed-up configuration directory. Convert both catalogs and archived source video snapshots, preserving identities, associations, and UTC intervals. The active loader validates JPEG data directly. An ongoing compatibility decoder or runtime configuration translation would keep a second video model in the application.
5. **Build container images locally from source.** Remove `.github/workflows/docker-publish.yml` to retire the automated image build and registry publication. Keep the Dockerfile and Compose files as the local build entry points.

Protocol baseline is ONVIF 26.06. Verify JPEG packetization, SDP, and replay against [ONVIF Streaming](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf) and [RFC 2435](https://www.rfc-editor.org/rfc/rfc2435). Validate operation names, request and response structures, and faults against the pinned [Media WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/media/wsdl/media.wsdl), [Media2 WSDL](https://github.com/onvif/specs/blob/26.06/wsdl/ver20/media/wsdl/media.wsdl), and [ONVIF XSD](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/schema/onvif.xsd), including their imports. Use the same release for Recording, Search, and Replay.

## Risks / Trade-offs

- Clients that only accept H.264 cannot play these video streams. Document the JPEG-over-RTP client requirement and verify interoperability with a JPEG decoder.
- JPEG bandwidth varies by image quality and resolution. Exercise the configured resolution, frame rate, and quality in media tests and keep shared encoding for equivalent synthetic profiles.
- Legacy profiles can use dimensions above the RTP/JPEG limit or dimensions that need adjustment. The conversion instructions must surface these values and require explicit replacement values before activation.
- Replay can read a saved video snapshot even after the profile has been edited. Include those snapshots in the conversion and verify replay across restart and archive gaps.

## Migration Plan

1. Stop the previous application and back up the complete configuration directory, including recording archive state.
2. Convert the active catalogs and persisted archive video snapshots. Review incompatible video dimensions and validate the converted copy. Preserve tokens, track settings, and UTC intervals.
3. Start the JPEG-only build with the validated copy. Check Media and Media2 responses, live SDP, and replay for an existing recording. To roll back, use the previous build with its configuration backup.
