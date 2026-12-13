# Design

## Context

`ChannelTopology` combines channel media catalogs for `MediaProfilesManager`. The implemented Media v1 list and lookup resolve entries through the active `VideoSource` catalog. Media v1 still lacks registrations for Options and Set. The shared dispatcher sends an empty HTTP 400 when an operation has no registered handler, matching the reported Options response. The repository confirms that Set has the same registration gap on Media v1.

## Goals / Non-Goals

**Goals**

Reuse the active catalog, media XML serialization, and SOAP fault handling. Keep list, lookup, Options, and Set consistent with the committed catalog and the capture geometry the emulator supports.

**Non-Goals**

This plan covers configuration management through the Media v1 endpoint. Live cropping, physical input reassignment, rotation, and new Media2 handlers are outside its scope.

## Decisions

1. Inject the media manager into both handlers. Enumerate `ReaderWriter()->ConfigsTree()` under `VideoSource`, treating an empty or absent collection as an empty list. Resolve individual tokens with `GetConfigByToken(token, "VideoSource")`; its `osrv::no_config` already maps to the Media SOAP Sender fault. Use the existing namespace-aware SOAP request parser for the required token. The dispatcher already holds the catalog lock while invoking a handler, so catalog reads and reference counts come from the same committed state.
2. Use `fill_soap_videosource_configuration` for the item fields and set `tt:UseCount` from `GetUseCount(token, "VideoSource")` in both read paths. The stored count can lag behind live profile attachments. Share the Media v1 item projection as needed and preserve the configured token, source token, bounds and view mode.
3. Keep the existing route and `READ_MEDIA` registrations. The SOAP 1.2 binding uses the Media v1 namespace `http://www.onvif.org/ver10/media/wsdl` and SOAP actions formed by appending `/GetVideoSourceConfigurations` or `/GetVideoSourceConfiguration`. The list response contains zero or more `trt:Configurations`; the lookup response contains one `trt:Configuration`. Both use `tt:VideoSourceConfiguration` with an unqualified `token` attribute and the ordered elements `tt:Name`, `tt:UseCount`, `tt:SourceToken`, and `tt:Bounds`. Verify against the project's June 2026 commit and the Media 24.12 service semantics. [Media 24.12 §§5.4.1–5.4.2](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf) · [Pinned Media WSDL](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/media/wsdl/media.wsdl) · [Pinned ONVIF XSD](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd) · [Included common XSD](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/common.xsd)
4. Register Options with `READ_MEDIA` and Set with `ACTUATE`. Reuse namespace-aware SOAP parsing. The pinned WSDL spells the Options action `http://www.onvif.org/ver10/media/wsdlGetVideoSourceConfigurationOptions/` and the Set action `http://www.onvif.org/ver10/media/wsdl/SetVideoSourceConfiguration`. Exercise the reported Options request with no action and a separate request using the WSDL action. The Options response contains one `trt:Options` containing the required `tt:BoundsRange` and physical input tokens.
5. Read Options from the active video source catalog and apply existing profile compatibility checks. For a profile-only query use its attached configuration when present, or its compatible entries when it has no source attachment. For both selectors require the configuration to be compatible with the profile. A query without selectors describes the device's available inputs and their capture size limits. Use fixed ranges for a selected input and advertise only geometry the emulator can apply. The generic range describes device limits and does not make an intermediate size valid for a selected input. [Media 24.12 §5.4.4](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf) · [Pinned ONVIF XSD](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd)
6. Resolve Set by the configuration's `token` attribute and validate the full request, including the required `ForcePersistence` boolean. Allow `Name` edits and round-trips of the existing source token and bounds. Derive `UseCount` from profiles and preserve the configured view mode. Report unsupported values with `ConfigModify` and actual conflicts with other uses with `ConfigurationConflict`. Use the manager's catalog lock and existing validated save path for `channels.config`, restoring the previous active state if saving fails. Both valid boolean values use the same persistent save path. [Media 24.12 §5.4.5](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf)

## Risks / Trade-offs

- A list derived from profile attachments would omit valid unused configurations and could repeat configurations shared by profiles. Exercise both cases with a temporary multichannel catalog.
- A response can pass XSD validation even when a source reference is wrong or `UseCount` is stale. Check each `SourceToken` against `GetVideoSources` and check counts after a committed profile attachment change.
- The reported request has a default operation namespace and carries HTTP Digest credentials. Reproduce that request shape with fresh test credentials against a locally built emulator, then exercise the standard action on a separate request.
- The Media2 Options handler currently ignores selectors and the Media2 Set handler acknowledges the request without saving it. The Media v1 implementation uses the shared catalog and persistence logic directly.
- A stored bounds range can advertise geometry the live pipeline cannot render. Verify fixed per-input geometry on a multichannel fixture with different source dimensions and verify that Set rejects unsupported geometry without modifying the configuration.
