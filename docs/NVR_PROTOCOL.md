# Multichannel NVR protocol references

The normative baseline is the ONVIF June 2026 release at commit
`68ee1b540a40f848c9599eba2c55b87547c588d6`. Individual documents retain their
own version numbers within that release. The paths below are relative to the
pinned source tree. [ONVIF release](https://github.com/onvif/specs/tree/68ee1b540a40f848c9599eba2c55b87547c588d6)

| Service specification | Version | WSDL under `wsdl/` |
| --- | --- | --- |
| Core, Device Management and Events | 26.06 | `ver10/device/wsdl/devicemgmt.wsdl`, `ver10/events/wsdl/event.wsdl` |
| Media | 24.12 | `ver10/media/wsdl/media.wsdl` |
| Media2 | 26.06 | `ver20/media/wsdl/media.wsdl` |
| Device I/O | 22.06 | `ver10/deviceio.wsdl` |
| Imaging | 22.06 | `ver20/imaging/wsdl/imaging.wsdl` |
| PTZ | 26.06 | `ver20/ptz/wsdl/ptz.wsdl` |
| Analytics | 26.06 | `ver20/analytics/wsdl/analytics.wsdl` |
| Recording Control | 26.06 | `ver10/recording.wsdl` |
| Receiver | 26.06 | `ver10/receiver.wsdl` |
| Recording Search | 26.06 | `ver10/search.wsdl` |
| Replay Control | 21.12 | `ver10/replay.wsdl` |
| Streaming | 26.06 | RTSP/RTP requirements in `doc/Streaming.xml` |

The common types come from `wsdl/ver10/schema/onvif.xsd` and its included
`common.xsd`. Event and metadata messages use the WSDL's WS-Addressing and
WS-Notification imports and `wsdl/ver10/schema/metadatastream.xsd`. The latter
includes `common.xsd` and imports `humanface.xsd` and `humanbody.xsd` from
`wsdl/ver20/analytics/`, which also contains `rules.xsd`. Resolve the external
SOAP, XML MIME, XOP and WS-Notification imports when loading the schemas.

Prepare a local cache for the validation scripts from the checkout.

```bash
python3 experiments/rtsp_metadata/contract.py --prepare --release 26.06 /path/to/contract
```

## Recording Control notifications

Recording Control 26.06 §§5.4–5.19 describe the recording, track and job
mutations. Section 5.29 describes their notifications. Topic-based PullPoint
selection and resynchronization follow Core 26.06 §§9.3–9.7 and the pinned
Events WSDL. [Recording Control 26.06](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf),
[Core 26.06](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf),
[PullPoint filters](EVENT_DELIVERY.md#topic-filters)

The `RecordingConfig` configuration events identify the committed recording,
track or job and carry a `Configuration` item with one typed payload child.
The corresponding ONVIF schema QNames are `tt:RecordingConfiguration`,
`tt:TrackConfiguration` and `tt:RecordingJobConfiguration`. These messages
omit `PropertyOperation`. An effective job-state transition also publishes
`JobState` as a separate property notification. Equivalent configuration
updates and failed mutations leave the configuration topic quiet.

The dynamic recording smoke test validates PullMessages against the pinned
Events WSDL imports and checks the payload QName and cardinality. It also
validates each configuration payload against its named type from `onvif.xsd`
because the `tt:ElementItem` wildcard permits lax validation.

## Operation checks

- Media 24.12 §5.2 and Media2 26.06 §5.1 define the profile lifecycle.
  Both services use `ACTUATE` for creation and deletion. Media takes
  `Name` and an optional `Token` and returns a `trt:Profile` of type
  `tt:Profile` without configuration attachments. Media2 takes `Name` and optional configuration references
  and returns `tr2:Token`. Media deletes by `ProfileToken`, and Media2
  deletes by `Token`. Both deletion responses have empty content.
  Media reports `Sender/InvalidArgVal/ProfileExists` for a duplicate token.
  Both services report `Receiver/Action/MaxNVTProfiles` when full and
  `Sender/InvalidArgVal/NoProfile` or `Sender/Action/DeletionOfFixedProfile`
  for unknown or fixed profiles. Both `GetServiceCapabilities` responses
  advertise the same startup capacity in their own `ProfileCapabilities`
  element's `MaximumNumberOfProfiles` attribute.
- Media `GetProfile` and `GetCompatible*Configurations` require a
  `ProfileToken`. Media2 `GetProfiles` uses optional `Token` and `Type`
  selectors, while Media2 `Get*Configurations` uses optional
  `ConfigurationToken` and `ProfileToken`. With neither selector the
  configuration query lists its entire catalog. Profile queries use
  `READ_MEDIA` and report `NoProfile` for an unknown selector. Attachments
  use `ACTUATE` and distinguish unknown configurations (`NoConfig`) from
  incompatible associations (`Receiver/Action/ConfigurationConflict`).
- Media 24.12 §§5.7–5.8 and Media2 26.06 §§5.2–5.4 define the forward
  audio configuration operations. Both services use `ACTUATE` for Set and
  profile attachment, and `READ_MEDIA` for configuration reads and options.
  Legacy Media requires `ForcePersistence` and treats either valid boolean
  as persistent. It includes a disabled multicast configuration and a
  `PT60S` session timeout in encoder readback. Media2's multicast element is
  optional. Both services reject active audio multicast settings.
- Audio encoder options queried by `ProfileToken` alone describe the attached
  encoder when present. A profile awaiting an encoder attachment reports its
  compatible encoder options. `ConfigurationToken` selects that encoder and
  any supplied `ProfileToken` checks compatibility with it. Requests without
  selectors report device-wide options.
- Both G.726 packings use SOAP `Encoding=G726`. Discover the configuration
  tokens through Media `GetCompatibleAudioEncoderConfigurations` or Media2
  `GetAudioEncoderConfigurations` with `ProfileToken`, then attach the selected
  token with Media `AddAudioEncoderConfiguration` or Media2 `AddConfiguration`.
  This emulator exposes AAL2 by token because the standard option fields have
  no packing selector. Standard option rows combine identical tuples. The
  selected RTP mapping appears in RTSP SDP. Legacy Media represents both
  G.711 laws as `G711`. Media2 exposes `PCMU` and `PCMA`.
- Streaming 26.06 §5 permits stopping streams that use superseded negotiated
  settings. The emulator renews those profile sessions at their stable URIs.
  [RFC 3551](https://www.rfc-editor.org/rfc/rfc3551.html),
  [RFC 4856](https://www.rfc-editor.org/rfc/rfc4856.html),
  [RFC 2326](https://www.rfc-editor.org/rfc/rfc2326.html)
- Media `GetStreamUri` takes `StreamSetup` and `ProfileToken` and wraps
  the URI in `MediaUri`. Media2 takes `Protocol` and `ProfileToken` and
  returns `Uri` directly. Snapshot requests use `ProfileToken` and the
  same service-specific response shapes. These operations use `READ_MEDIA`.
- Media 24.12 §§5.4.1–5.4.2 use `READ_MEDIA` on the Media v1 endpoint.
  The SOAP 1.2 actions are
  `http://www.onvif.org/ver10/media/wsdl/GetVideoSourceConfigurations` and
  `http://www.onvif.org/ver10/media/wsdl/GetVideoSourceConfiguration`.
  The list request has empty content and its response has zero or more
  `trt:Configurations` elements. The lookup takes one
  `trt:ConfigurationToken` of type `tt:ReferenceToken` and returns one
  `trt:Configuration`. Both responses use `tt:VideoSourceConfiguration`
  for each entry, with `SourceToken` identifying a physical input from
  `GetVideoSources` and `UseCount` reflecting current profile attachments.
  The list includes entries with no attachments. An unknown configuration
  token in the lookup returns `Sender/InvalidArgVal/NoConfig`.
  [Media 24.12](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf)
  [Pinned Media WSDL](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/media/wsdl/media.wsdl)
- Media 24.12 §§5.4.4–5.4.5 cover video source options and updates.
  `GetVideoSourceConfigurationOptions` uses `READ_MEDIA` and takes optional
  `ConfigurationToken` followed by optional `ProfileToken`. With a profile
  alone it uses the attached source configuration or the profile-compatible
  catalog when there is no attachment. With both selectors the configuration
  must be compatible with the profile. The response has one `trt:Options` with
  physical source tokens and their capture bounds. For a selected configuration
  each range has identical minimum and maximum values. An empty request
  reports device-wide source tokens and capture size limits. Unknown selectors
  return `NoConfig` or `NoProfile` under `Sender/InvalidArgVal`.
  The pinned SOAP 1.2 action is
  `http://www.onvif.org/ver10/media/wsdlGetVideoSourceConfigurationOptions/`.
  The service also accepts requests identified by the SOAP body alone.
- Media v1 `SetVideoSourceConfiguration` uses `ACTUATE` and the SOAP 1.2
  action `http://www.onvif.org/ver10/media/wsdl/SetVideoSourceConfiguration`.
  It takes `Configuration` of type `tt:VideoSourceConfiguration` followed
  by the required `ForcePersistence` boolean. Either boolean value saves
  supported name changes before the service returns an empty response element.
  The source token and capture rectangle are fixed for the configuration.
  `UseCount` stays derived from profile attachments. An unknown configuration
  returns `Sender/InvalidArgVal/NoConfig`. Unsupported settings return
  `Sender/InvalidArgVal/ConfigModify`, and conflicting changes return
  `Receiver/Action/ConfigurationConflict`. Failed saves preserve the active name.
  [Media 24.12](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf)
  [Pinned Media WSDL](https://raw.githubusercontent.com/onvif/specs/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/media/wsdl/media.wsdl)
- Media and Device I/O source lists use `READ_MEDIA`. Device I/O returns
  repeated `Token` elements for `GetVideoSources` and `GetAudioSources`.
  Imaging `GetImagingSettings` uses `READ_MEDIA` and takes a physical
  `VideoSourceToken`, with `NoSource` for unknown sources and
  `NoImagingForSource` for sources without imaging support. PTZ
  `GetCompatibleConfigurations` uses `READ_MEDIA` and a media profile
  token. Its response contains zero or more `PTZConfiguration` elements.
- Analytics `GetSupportedRules`, `GetRules`,
  `GetSupportedAnalyticsModules` and `GetAnalyticsModules` select a
  configuration with `ConfigurationToken`. These queries use `READ_MEDIA`.
  `CreateRules` uses `ACTUATE` and distinguishes `NoConfig`,
  `InvalidRule`, `RuleAlreadyExistent` and `ConfigurationConflict`.
- Event `SetSynchronizationPoint` acts on the subscription endpoint and has
  an empty body. `PullMessages` returns `CurrentTime` and `TerminationTime`
  before its notification elements. Media and Media2 `SetSynchronizationPoint`
  instead select a media profile by token. Use the advertised event topic and
  its message description to choose source fields for each notification.
- Recording Control list and state queries use `READ_MEDIA`.
  `SetRecordingJobMode` uses `ACTUATE`, takes `JobToken` then `Mode`, and
  distinguishes `NoRecordingJob` from `BadMode`. A local media profile is
  identified by a source reference with type
  `http://www.onvif.org/ver10/schema/Profile` and the profile token. The
  recording source descriptor may also carry the physical `VideoSourceToken`.
  An Active job keeps its configured Mode during a randomized gap or priority preemption.
  `GetRecordingJobState` reports Idle transfer state for that gap.
- Recording Control 26.06 §5.20 defines `GetRecordingOptions` on the
  Recording Control endpoint with SOAP 1.2 action
  `http://www.onvif.org/ver10/recording/wsdl/GetRecordingOptions` and
  `READ_MEDIA` access. Pass a Recording Control `RecordingToken` of type
  `tt:RecordingReference` from `GetRecordings`. The WSDL orders `Job` before
  `Track` in the response's `Options`. The emulator reports spare tracks by
  type, spare jobs within the per-recording limit, and compatible local
  profiles in `CompatibleSources`.
  The recording token survives stopping the job and clearing footage.
  Unknown recording tokens return `Sender/InvalidArgVal/NoRecording`.
  [Recording Control 26.06](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf)
- Recording Control 26.06 §5.25 defines the empty `GetServiceCapabilities`
  request with `PRE_AUTH` access. Device `GetServices` includes the same
  Recording Control `Capabilities` under the Device capability wrapper when
  `IncludeCapability` is `true` or `1`. The wrapper is omitted for `false` or
  `0`, and an entry disabled in `device.config` is omitted entirely.
  The startup payload advertises options, metadata recording, the supported
  encoding list, and the simulator's recording capacity and rate limits.
  [Recording Control 26.06](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf)
  [Core 26.06 §8.1.2.2](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf)
- Recording Control 26.06 §§5.4–5.19 define the recording, track, and job
  lifecycle. Delete responses have empty operation content inside SOAP 1.2
  envelopes. Capacity faults use Receiver/Action. Invalid references use
  Sender/InvalidArgVal with the operation-specific detail. Configuration,
  lifecycle, job state, and track-data deletion topics follow §5.29.
  [Recording Control 26.06](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf)
- Receiver configuration and RTSP connection states follow Receiver 26.06
  §§5.1–5.5. The pinned WSDL spells the setter field `Mode` and the state
  response field `ReceiverState`. The common types define UDP, RTSP
  interleaving, and HTTP tunneling as distinct transports. Receiver events
  follow §5.6. [Receiver 26.06](https://www.onvif.org/specs/2606/ONVIF-Receiver-Service-Spec-v2606.pdf)
  [Pinned Receiver WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/receiver.wsdl)
- `FindRecordings` takes `Scope`, optional `MaxMatches`, and
  `KeepAliveTime`. `GetRecordingSearchResults` takes a `SearchToken` and
  optional result counts and wait time. Both result operations serve an eager
  snapshot, return immediately when work is finished, and retire the token
  with the final page. An unknown search session produces `InvalidToken`.
  [Recording Search 26.06 §§5.2.3, 5.7–5.10](https://www.onvif.org/specs/srv/rsrch/ONVIF-RecordingSearch-Service-Spec.pdf)
- Device `GetServices` lists the Search address for the request transport and
  includes the Search capability element when `IncludeCapability` is true.
  The payload is the same as Search `GetServiceCapabilities`.
  [Core 26.06 §8.1.2.2](https://www.onvif.org/onvif/specs/core/ONVIF-Core-Specification.pdf)
  [Device WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/device/wsdl/devicemgmt.wsdl)
- Replay `GetReplayUri` takes `StreamSetup` and
  `RecordingToken`, with `NoRecording` for unknown archive identities and
  `InvalidStreamSetup` for unsupported transport selections. Search and replay
  use `READ_MEDIA` for these operations.
- Recording Search `GetMediaAttributes` uses `READ_MEDIA` and accepts zero or
  more `RecordingTokens` followed by a required `Time`. It returns track
  attributes when that time falls in a recorded interval. The video attributes
  come from the saved JPEG configuration. The validity bounds cover the
  contiguous interval, and search returns `InvalidToken` for an unknown
  recording. [Recording Search WSDL 26.06](https://github.com/onvif/specs/blob/26.06/wsdl/ver10/search.wsdl)
- For active synthetic recordings, Search and Replay expose complete one-second
  chunks measured from the start of each open interval. Stopping a recording
  commits its exact end, including any partial second. A Search session keeps
  the coverage captured when it began.
- `FindEvents` and `GetEventSearchResults` use `READ_MEDIA`. Search combines
  included sources and recordings, then applies the recording information
  filter. It supports the Concrete and ConcreteSet topic dialects, the
  ItemFilter message dialect, and the recording information XPath dialect.
  Virtual start-state results match the topic filter and carry forward-time
  property values in either direction. A completed page closes its event
  session. The deprecated `GetSearchState` remains available for compatibility.
  Unknown, expired, finished, and wrong-kind result tokens return
  `InvalidToken`. Unsupported filters return `InvalidFilterFault`.
  The generated Event topic set describes the archive's recording and track
  state topics. These notifications are available through Search.
  [Recording Search 26.06 §§5.2, 5.9–5.10 and 5.19–5.22](https://www.onvif.org/specs/srv/rsrch/ONVIF-RecordingSearch-Service-Spec.pdf)
  [Pinned WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/search.wsdl)
- Replay selects the next available sync point when a clock range starts
  in a gap. The range end is exclusive. A successful PLAY delivers one
  contiguous synthetic JPEG fragment with the archive time in its ONVIF
  RTP extension. A range without eligible footage returns RTSP 457.
  [Streaming 26.06 §§6.3 and 6.5.4](https://www.onvif.org/specs/stream/ONVIF-Streaming-Spec.pdf)
  [RFC 2326 §11.3.8](https://www.rfc-editor.org/rfc/rfc2326.html#section-11.3.8)

## JPEG encoder operations

Media 24.12 §§5.5.4–5.5.5 and Media2 26.06 §5.2 define the encoder operations.
Both encoder catalogs describe the same JPEG resolution, frame rate and
quality. Media uses `tt:JPEG` options with a frame-rate and encoding-interval
range. Media2 uses JPEG option rows with the supported frame rate and its
required bitrate range. The emulator uses a zero-to-zero bitrate range to
represent the absence of a selectable bitrate and omits the optional
rate-control block from encoder reads. Generic Media options summarize the
configured resolutions and ranges. Clients can query a specific encoder for
its exact tuple.

The Channels administration page stages video edits for restart. An authorized
`SetVideoEncoderConfiguration` request persists supported JPEG resolution, frame
rate and quality in both catalogs and applies them to new RTSP sessions at the
existing URI. Omitting `RateControl` keeps the configured frame rate. The encoder
uses all input frames and treats `BitrateLimit` as a hint without changing its
variable output bitrate. SOAP quality edits are rounded to the encoder’s nearest
step. Unsupported settings return `InvalidArgVal/ConfigModify`. Unknown tokens
return `NoProfile` or `NoConfig` as applicable. Media2 options return
`InvalidArgVal/IncompatibleConfiguration` for a profile and encoder owned by
different channels. Both services require `READ_MEDIA` for options and `ACTUATE`
for setters.

Streaming 26.06 and RFC 2435 describe JPEG payloading. Clients need baseline
JPEG over RTP for live video and replay. Device GetScopes and WS-Discovery
omit the `Profile/Streaming` scope reserved for Profile S. Transport capability
flags describe the supported RTP and RTSP transports. [ONVIF Profile S v1.3, §9](https://www.onvif.org/wp-content/uploads/2019/12/ONVIF_Profile_-S_Specification_v1-3.pdf)
