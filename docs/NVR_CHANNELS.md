# NVR channel topology

## Audio Output

Use **NVR Channels → Audio Output** to choose disabled, default speaker, or
file capture for each channel. In file mode, choose WAV, raw PCM, or MP3 and
enter an absolute directory that already exists and is writable in the emulator's
filesystem. For a container, enter the container path of the mounted directory.
Select the live profiles that should have both audio output and decoder attachments,
then save and restart to activate the topology.

Each channel in `channels.config` requires an `audioOutput.mode` of
`disabled`, `speaker`, or `file`. File mode requires `format` (`wav`, `raw`, or
`mp3`) and `directory`. Enabled channels declare exactly one entry in each of
`media.AudioOutput` and `media.AudioDecoder`. The output entry's `OutputToken`
identifies the physical output. Profile `AudioOutput` and `AudioDecoder` fields
reference the corresponding configuration tokens. For existing channels without
talkback settings, add `"audioOutput": {"mode": "disabled"}` before startup.
Omit or empty both talkback catalogs and clear profile links for disabled channels.
For an existing enabled channel that relied on generated catalogs, add both
entries using its existing profile references and a unique physical output token.

`server_configs/channels.config` holds the saved channel topology. The
`channels` array contains between one and 32 entries. Each entry contains
a stable channel `token`, a display `name`, a physical `videoSource` with
its own token, width, height and frame rate, and a `media` catalog.

Each catalog follows the structure of the media profiles schema. A stream
is defined by an entry in `MediaProfiles` referencing its video source and
encoder configurations by token. The source configuration's `SourceToken`
references the physical video source within the channel. Audio source
configurations similarly reference that channel's physical audio sources.
Leave the forward audio catalogs empty and omit their associations for a
video-only channel. Profile and configuration tokens must be unique within
their respective catalogs across the topology. Keep existing tokens when
renaming a channel.

The configuration API validates the entire document and rejects saves with
a stale revision. A successful save stages the document for restart.

The server reads this document at startup and combines the channel catalogs into
one active media catalog. Media and Media2 use the same configuration identities.
The two video encoder descriptions must agree on the stream settings they share.
The **Configuration** catalog and active profile table group entries by
running channel. Use **NVR Channels** in the sidebar to change the saved
channel count, clone channels from a template, and edit components or streams
before restart.

The bundled channel and newly cloned configurations have display names such as
`CH01 - Main stream` and `CH02 - Video encoder 1`. You can edit the display
names in **Configuration**. New cloned configurations also get a token with
the type, channel number, and a unique suffix, such as
`VideoSourceConfig_CH02_1_…`. Names can change while the tokens assigned to
existing profiles and configurations stay stable.

Media profile changes made over SOAP persist to the topology. A new profile
without any attached configuration is stored in `unassignedProfiles`. Its first
attachment selects the owner channel. Removing the attachment leaves the
ownership in place. When a saved draft and a live mutation change the same
resource, the live mutation returns a configuration conflict. A successful
mutation invalidates editor revisions based on older file contents.

Clients can create and delete non-fixed profiles through either Media endpoint.
Both services share the device-wide capacity configured in
`media2.config` at `GetServiceCapabilities2.ProfileCapabilities.MaximumNumberOfProfiles`.
The bundled limit is three, including two preconfigured profiles. At startup,
the emulator raises the effective limit to the number of loaded profiles if
necessary. The advertised limit stays constant until restart. Fixed profiles
and unassigned profiles count toward the limit. Deleting a non-fixed profile
frees a slot for either service. Video source configuration options continue
to report their own per-source limits.

See the [pinned ONVIF contract](NVR_PROTOCOL.md) for the affected operations and
schemas.

## Live delivery

Media and Media2 return the same stable path under `/onvif/profile/`, keyed
by the profile token. RTSP supports UDP and TCP and can use the configured HTTP
or HTTPS tunnel transport. Live video uses baseline JPEG over RTP. Each axis
must be a multiple of eight between 8 and 2040 pixels. Set an integral frame
rate from 1 to 120 fps and quality from 0 to 10. The encoder rounds quality
to the nearest step on GStreamer’s 0–100 scale. The bundled profiles use
1280×720 and 640×480. Manual RTSP aliases use 640×320.

Matching synthetic video settings and effective [Media2 OSD output](MEDIA2_OSD.md)
share one on-demand JPEG encoder across profile mounts. Each mount handles its
own audio and metadata tracks. On an OSD change, the RTSP worker prepares
compatible producers and switches the existing subscriptions while carrying
forward their video timestamps. Producers stop after their last subscriber leaves.
A file-backed profile uses an independent JPEG decoder and encoder and
refreshes the compositor from the committed catalog.

### Channel video input

In **NVR Channels**, choose the **Video input** for each channel and save the
topology. Restart to activate the selection. **Use device setting** inherits
`fileStreaming` from `common.config`. **Synthetic** selects test video.
**JPEG file or sequence** takes an absolute path visible to the emulator,
including the container filesystem when using Docker.

The corresponding optional `videoSource.input` settings in `channels.config`
are `{"mode":"synthetic"}` and `{"mode":"file","path":"/media/camera/frame%04d.jpg"}`.
Omit `input` to inherit the device setting. A numbered sequence starts at index
zero. Profile streams use the input selected by their video source's owner
channel. The manual aliases use the device setting.
See [video and file input](../BUILD.md#video-and-file-input) for sequence syntax.

### Upgrade saved video configuration

Stop the old server and back up the complete configuration directory, including
`recording_archive.json` if present. Run the converter from the checkout using
the [configuration validation dependencies](../schemas/README.md).

```bash
python3 scripts/convert_video_to_jpeg.py /path/to/backup /path/to/jpeg-config
python3 scripts/validate_configs.py /path/to/jpeg-config
./build/main /path/to/jpeg-config
```

Choose a new destination directory. The converter reads the backup and validates
both converted catalogs before publishing the new directory. It preserves
channel, profile and encoder tokens, track associations, recording and job
tokens, and UTC intervals. It converts each archived source video snapshot
independently of its current profile. If a dimension falls outside the JPEG
limits, use the reported path and token to choose a replacement in a working copy of
your backup. Both catalogs must describe the same settings for each encoder
token. The converter reports mismatches, including those in older standalone
`media_profiles.config` files, so you can choose the intended values. If file
streaming is enabled, point it at a supported JPEG input before launch. The
previous build can still use the original backup for rollback.

### Forward audio

A profile with an AudioSource and an AudioEncoder attachment streams the
selected physical input as a deterministic test tone. A complete audio pair
can stream by itself. Video-only profiles omit the forward audio track.
Source choices and encoder tokens belong to the channel that owns the profile.

| Audio mode | Bitrate (kbps) | RTSP SDP encoding | RTP payload type |
| --- | --- | --- | --- |
| G.711 μ-law | 64 | `PCMU` | 0 |
| G.711 A-law | 64 | `PCMA` | 8 |
| G.726 RFC 3551 | 16, 24, 32, 40 | `G726-<kbps>` | 97 |
| G.726 AAL2 | 16, 24, 32, 40 | `AAL2-G726-<kbps>` | 97 |

These modes use an 8 kHz mono RTP clock. RFC 3551 G.726 packs each codeword
least significant bit first, including across octets. AAL2 packs codewords
most significant bit first. G.726 type 97 is dynamic and belongs to the SDP
presentation. [RFC 3551 §4.5.4](https://www.rfc-editor.org/rfc/rfc3551.html#section-4.5.4)

In `channels.config`, each encoder has a token, editable `Name`, `Encoding`,
`WireVariant`, `Bitrate` in kbps and `SampleRate` in kHz. `WireVariant` takes
`PCMU`, `PCMA`, `G726`, or `G726-AAL2`, with `Encoding=G726` for both
packings. An explicit AAC LATM encoder can use `WireVariant=AAC` and
`Encoding=MP4A-LATM`, with bitrates of 16, 24, 32, 48 or 64 kbps and sample
rates of 8, 16, 24, 32 or 48 kHz. Supported legacy entries inherit a variant
from their encoding. `G711` defaults to μ-law and `G726` to RFC 3551 packing.
The emulator supplies missing G.711 and G.726 variants in channels with
audio inputs and retains existing tokens. Declare additional encoder tokens
when profiles need independent bitrate settings for the same variant.
Audio options and use counts are derived from supported modes and active
profile associations. Legacy audio option templates can be removed.

Apply live settings through Media, Media2 or **NVR Channels → Live audio**.
An effective input or format change ends affected sessions. Reconnect and
use DESCRIBE, SETUP and PLAY again at the existing profile URI. A display-name
edit or an attachment with identical wire settings keeps the current sessions.
The manual `/Live&HighStream` alias uses the startup audio settings and its
file or test input. The manual `/Live&LowStream` alias carries only video.
See [RTSP transports](RTSP_HTTP.md) and [the ONVIF contract](NVR_PROTOCOL.md).

## Detectors

Choose a video source in **Detectors** to edit its rules and timer settings.
`Analytics` entries may specify `supportedRules`, `supportedSceneModules`,
and `sceneModules`. Omitted lists use the built-in inventory. Empty lists
select an empty inventory. Each analytics configuration supports up to four
rules. Per-source timing and enablement overrides are stored in `event.config`
under `ChannelDetectors`. Motion alarms, cell motion, and sound detection
use the selected source's component inventory and each has independent
automatic and manual controls. Digital inputs remain device-wide.

Use a PullPoint subscription or the journal to verify the source and rule
associated with an event. An RTSP profile's metadata uses its own video source
and analytics configuration. Sharing JPEG between profiles preserves this
routing.

## Recording

The shipped `common.config` sets `recording.initialize_archive` to `true`.
On the first startup without `recording_archive.json`, the server opens an
Active continuous job on each channel's first video-capable profile in
`channels.config`. All channels share a UTC boundary. The server seeds the
preceding 24 hours of synthetic footage and continues recording from that
boundary. Each channel needs a video-capable profile, and the configuration
directory must be writable. The shipped main profile `ProfileToken0` uses
`MetadataToken0`. With the shipped metadata transport setting enabled, its live
stream and fresh archive both contain Video, Audio, and Metadata.

Set `recording.initialize_archive` to `false` for a fresh empty archive and
explicit job setup. Older configuration files that omit this setting also start
empty. An existing archive takes precedence, including after a stop or clear
and after deleting the last recording.

Adding Metadata to a live profile preserves the recording and job tokens,
saved track descriptors, and historical intervals of an existing archive.
Recordings saved with Video and Audio still match filters for those tracks.
To create a Metadata-enabled recording on an unused channel, enable
`rtsp_metadata.enabled`, associate a Metadata configuration with the desired
profile, and select that profile when starting or filling the recording in
**Recording Storage**. If the only channel already has a saved recording,
copy the configuration files and resources to a separate writable directory
without `recording_archive.json`. Check the profile association and start the
server with that directory. With `recording.initialize_archive=true`, startup
creates a fresh recording from the first video-capable profile.

For a channel without a recording, select a stream and start simulation in
**Recording Storage**. This creates the channel's recording and job. The channel
association retains the selected profile when its job is deleted. Start or
Fill can reattach a job to the same recording when a job slot is available.
An Active continuous job keeps eligible track intervals open. An Active
randomized job alternates recorded phases and gaps using the saved bounds.
Stopping in either phase keeps all elapsed footage and cancels future phases.
A later start begins with a recorded phase. A graceful restart checkpoints
open footage and starts a fresh phase for previously Active jobs with available
source profiles. Jobs with unavailable sources retain their configured mode and
history, and winning tracks report a source error. Restart downtime has no
footage. After an unclean exit the server
keeps closed intervals and recovers an uncheckpointed open interval at its
saved start without assuming how long the old process kept recording.

The archive is stored as `recording_archive.json` in the configuration
directory. Stored intervals use UTC microseconds since the Unix epoch. Coverage
includes the start and excludes the end, merges adjacent and overlapping spans,
and omits zero-length spans recovered after an unclean exit. Archive version 1
stores job and Receiver configurations independently of recordings. Each recording
stores its tracks, history with source snapshots, template, and any channel association.
When loading a legacy archive, the emulator preserves the recording and job
tokens, derives the original track tokens, copies the legacy spans to each
recorded track, and preserves recorded mode transitions. Entries without a
template use the continuous template. The first successful save replaces the
legacy file atomically. An archive with zero recordings stays empty on restart.
Restore the pre-upgrade configuration and archive together when downgrading.

Recording Control at `/onvif/recording_service` exposes the recording, track,
and job lifecycle, job mode and state, and `GetRecordingOptions`. Mutations use
`ACTUATE`, reads use `READ_MEDIA`, and `GetServiceCapabilities` uses `PRE_AUTH`.
A SOAP-created recording starts with unlimited retention and three empty tracks
with tokens `VIDEO001`, `AUDIO001`, and `META001`. Retention applies to that
recording's track histories at microsecond precision. Track descriptions can change and types remain
fixed. Deletion frees the slot and retires the token.

Two jobs can target the same recording. Their configured modes persist, and
the highest-priority Active job wins each mapped track independently. An equal
priority favors the most recently activated job. Recording Storage shows the
channel association, job mode and effective state, and combined track coverage.
Only channel-managed recordings appear in the channel table.

Query options with a token from `GetRecordings`, including after stopping a job
or clearing footage. Options report spare job and track slots, plus local
profiles that can supply compatible tracks. Unknown tokens return `NoRecording`,
`NoTrack` or `NoRecordingJob`. A full slot pool returns `MaxRecordings`,
`MaxTracks` or `MaxRecordingJobs`.

Recording Control reports the same startup capabilities directly and through
Device `GetServices`. `MaxRecordings` counts one slot per configured channel,
one per retained channel outside the current topology, and sixteen standalone
SOAP slots. `MaxRecordingJobs` counts two jobs per recording slot. The limits
remain stable during the run. The encoding list includes JPEG and supported
audio from startup channel catalogs, retained archive descriptors, and the
Receiver when enabled. PCMU and PCMA share the ONVIF encoding name `G711`.

`MaxRate` is a modeled per-recording budget in kbit/s. The video share is
the maximum supported JPEG width and height (2040 pixels each) times
120 frames/s and 24 nominal bits/pixel, divided by 1000 and rounded up.
The budget adds the highest supported single audio track bitrate and
1 kbit/s for the synthetic metadata track. `MaxTotalRate` multiplies that
budget by the number of slots. These figures describe the simulator's
capacity model. Actual JPEG sizes vary, and the archive stores intervals
and descriptors while replay synthesizes the media on demand.

### Receiver recording sources

The Receiver service at `/onvif/receiver_service` is enabled in the shipped
`device.config`. It advertises 32 receiver slots and a maximum URI length of
2,048 characters. Set the Receiver entry's `Enabled` field to `false` to disable
the service. Clients can create and configure Receivers, query their state, and
select `AlwaysConnect`, `AutoConnect`, or `NeverConnect`. Recording jobs can
request automatic creation and receive a Receiver token in their configuration.
Jobs can share a Receiver. The archive removes automatically created Receivers
when their last job reference disappears.

When a job requests automatic creation without a source token, the emulator
initializes the Receiver in `AutoConnect` mode with unicast RTP interleaved
over RTSP/TCP. The URI points to the built-in synthetic `/Live&HighStream`
mount. It uses the configured local RTSP listening port and bind IPv4 address,
with `127.0.0.1` for a wildcard bind. Advertised addresses and port overrides
do not affect this local connection.

The emulator saves the initial URI with the Receiver and the job. Use the
returned Receiver token in `ConfigureReceiver` to replace the URI and
transport or to update a saved URI after a change to the listener. Existing
Receivers keep their saved configuration on reload. For a legacy Receiver
with an empty URI, configure a reachable source before starting the job.

For scoped IPv6 link-local sources, the emulator accepts and saves an
unbracketed RTSP URI such as `rtsp://fe80::1234%10:8555/stream`. Receiver SOAP
responses and the RTSP client use the bracketed form with an escaped zone
delimiter, `rtsp://[fe80::1234%2510]:8555/stream`. The numeric zone is the
interface index in the emulator's
Linux network namespace. A Windows, WSL, or container interface can have a
different index. Use the interface on the same link as the source. A valid
configuration is saved even if the scope cannot be resolved or the stream
cannot be reached. The Receiver reports the failure through its connection
state and the Event service.

To exercise local link-local ingest, use the development container's Python
GStreamer bindings and pass `--ipv6-interface <interface>` to
`unit_tests/dynamic_recording_smoke.py`. The chosen interface must have a usable
IPv6 link-local address in the container. The test starts its own IPv6 RTSP
producer on that link. In a disposable Docker bridge container, IPv6 can be
enabled on the container interface using the network endpoint option
`--network 'name=bridge,driver-opt=com.docker.network.endpoint.sysctls=net.ipv6.conf.IFNAME.disable_ipv6=0'`.

Use unicast `UDP` for RTP/UDP, `RTSP` for direct interleaved TCP, or `HTTP`
for RTSP tunneled over HTTP/TCP. The HTTP transport also accepts an HTTPS URI
with certificates trusted by the emulator. Incoming JPEG, H.264 and H.265
video is decoded to determine the available format. Replay synthesizes JPEG
at the recorded, RTP/JPEG-compatible dimensions and frame rate. Supported
audio includes G.711, G.726 and AAC configurations the emulator can synthesize.
Supported metadata uses the ONVIF RTP media type. The archive retains the
stream descriptors and UTC coverage. Playback generates test patterns,
audio, and empty metadata. The Receiver publishes connection state and failure
notifications through the Event service. Event URIs omit credentials and query
parameters.

For contract references, see [NVR protocol](NVR_PROTOCOL.md).

### Recording Search and replay

Search supports recording summaries, information,
time-scoped media attributes, and paginated recording and event sessions.
Event results describe track availability and job mode changes in the saved
archive. Search can return virtual state at the requested start and at both
boundaries of a reverse search. A token keeps the snapshot it started with.
Recording and event result pages report `Searching` while results remain.
Each successful request on an unfinished session renews its keep-alive window.
Stop polling once a page reports `Completed`. The server releases the token
with that page, and further requests return `InvalidToken`.
Detector history, general virtual property events, dynamic SOAP recording and
track creation, exports, and retention editing are outside the simulation.

Replay supports forward playback for one contiguous archived interval per
PLAY request. A clock range starting in a gap begins at the next recorded
fragment if it starts before the requested end. The first RTP timestamp
identifies that fragment's start. If the range contains no footage, PLAY
returns RTSP `457 Invalid Range`. Playback ends at the selected fragment's
boundary or the requested end, whichever comes first. Request the next
fragment separately. Metadata replay produces synthetic empty metadata
frames for the selected track. Forward archive replay uses real-time pacing
by default, or with `Rate-Control: yes`. With `Rate-Control: no`, the server
sends RTP without real-time pacing over unicast UDP or interleaved TCP.
RTP timestamps follow the synthetic media sampling clock, and the ONVIF RTP
extension carries the synthesized archive UTC time. In this mode, any RTCP
Sender Reports carry zero RTP and NTP timestamps. Gap and termination flags,
reverse playback, and frame-type selection are outside the simulation.

Each replay video frame shows the archived date and time carried by that
frame's `0xABAC` RTP extension. The built-in label uses `yyyy-MM-dd HH:mm:ss`
in the emulator process's local time zone, including the offset in effect on
the recorded date. The first frame after a seek shows the selected archive
point. RTSP clock ranges and the NTP timestamp on the wire use UTC. Replay's
label is independent of the live OSD settings in Media2 and WebUI.

To reposition during forward synthetic archive replay, send an aggregate PLAY
on the existing RTSP session with the desired UTC range. For example, start
playback at 00:00:00 UTC with `Rate-Control: no`. After receiving footage past
00:00:05 UTC, send this request using the recording URI and session from SETUP.
Omit `Rate-Control` on both PLAY requests for default pacing.

```rtsp
PLAY rtsp://127.0.0.1:8554/onvif/replay/RECORDING_TOKEN RTSP/1.0
CSeq: 4
Session: SESSION_ID
Require: onvif-replay
Range: clock=20200101T000005.000000Z-
Rate-Control: no
Immediate: yes
```

The server replaces the running segment on the negotiated UDP or interleaved TCP
transports. It returns `200 OK` with the matching CSeq, the same Session,
`Rate-Control: no` for the request above, and RTP-Info with the first
replacement packet's sequence number and RTP timestamp for each negotiated
track. That packet has an ONVIF extension (`0xABAC`) with the selected archive
timestamp, the low byte of the new PLAY CSeq, and the discontinuity bit (`D=1`).
Later packets carry the new sequence byte and follow the replacement segment's
archive time.
If the range contains no footage, `457 Invalid Range` leaves the previous
segment playing with its original sequence byte. The exchange follows
[ONVIF Streaming 26.06 §§6.3–6.5, 6.6.3, 6.10 and 6.11](https://www.onvif.org/onvif/specs/stream/ONVIF-Streaming-Spec.pdf#page=34)
and uses the existing [Replay Control 21.12 §5.1](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf)
`GetReplayUri` entry point and [pinned WSDL and schemas](NVR_PROTOCOL.md).

Search `GetMediaAttributes` reports the saved JPEG encoding, resolution and frame
rate for the requested interval. A query in a gap yields no media attributes
for that recording. Cleared recordings retain their identities and omit data
bounds and tracks in Search recording information until footage is available.
If the whole archive is empty, the recording summary uses the Unix epoch for
its required time fields. Replay SDP signals the saved format. The recording path uses the
advertised RTSP or tunnel endpoint. See the
[GStreamer RTSP range API](https://gstreamer.freedesktop.org/documentation/rtsplib/gstrtsptransport.html#gst_rtsp_range_get_times).

### Query Replay Control capabilities

POST an empty SOAP 1.2 `GetServiceCapabilities` operation to the Replay XAddr
returned by Device `GetServices`. The shipped path is `/onvif/replay_service`.
The operation uses `PRE_AUTH` and returns the same capabilities on an empty
archive. Use the content type
`application/soap+xml; action="http://www.onvif.org/ver10/replay/wsdl/GetServiceCapabilities"`.

```xml
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope">
  <s:Body>
    <GetServiceCapabilities xmlns="http://www.onvif.org/ver10/replay/wsdl"/>
  </s:Body>
</s:Envelope>
```

The SOAP body contains this response.

```xml
<trp:GetServiceCapabilitiesResponse xmlns:trp="http://www.onvif.org/ver10/replay/wsdl">
  <trp:Capabilities ReversePlayback="false" RTP_RTSP_TCP="true" SessionTimeoutRange="10 3600"/>
</trp:GetServiceCapabilitiesResponse>
```

`RTP_RTSP_TCP="true"` advertises interleaved RTP over RTSP/TCP.
`SessionTimeoutRange="10 3600"` gives the supported bounds in seconds.
The starting timeout is 60 seconds. See [Replay session configuration](architecture.md#replay-session-configuration).
The emulator has no Replay WebSocket transport, so it omits
`RTSPWebSocketUri`. Device `GetServices` includes the same Replay capabilities
for an enabled Replay entry when `IncludeCapability` is true.
[Replay Control 21.12 §5.5](https://www.onvif.org/specs/2112/ONVIF-Replay-Service-Spec-v2112.pdf)
· [Replay WSDL in the pinned 26.06 bundle](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/replay.wsdl)
· [Core 26.06 §8.1.2.2](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf)

### Query a prepared recording archive

1. Start the emulator with a disposable copy of `server_configs`, an empty
   archive, and `recording.initialize_archive=false`. Enable
   `rtsp_metadata.enabled` and associate a metadata configuration with the
   profiles that should expose a Metadata track. To exercise track filters,
   configure three channel profiles for Video, Video+Metadata, and
   Video+Audio+Metadata. The Audio track requires both audio source and encoder
   associations.
2. In **Recording Storage**, select a profile on each channel. Fill a completed
   UTC interval using the **Continuous** template on at least one channel and
   leave the jobs Idle. For a known gap, fill a separate channel from
   `2020-01-01T00:00:00Z` to `2020-01-01T00:00:25Z` with both recording
   bounds set to 10 seconds and both gap bounds set to 5 seconds. Its two
   recorded intervals are `00:00:00–00:00:10Z` and `00:00:15–00:00:25Z`.
   Convert the UTC times to your browser's local zone when entering the fill period.
   In **Archive coverage**, select that channel and choose **Latest footage**
   to see the date. The time axis uses the browser's local zone and measures
   elapsed time between the date boundaries, including on 23- or 25-hour
   days. Filled portions show recorded footage and blank portions show gaps.
   Scroll the mouse wheel over the timeline to zoom around the pointer, or
   choose an hour from **Time window**. The scale adds minute and second
   labels as the window narrows. Point at a segment for its exact times. UTC offsets
   distinguish repeated clock times. Open **Interval details** to read the
   exact endpoints clipped to the selected window, and use **Previous
   intervals** and **Next intervals** to page through them.
3. Use Recording Control `GetRecordings` to find the channel by its source
   name and copy the returned `RecordingToken`. Call Search
   `GetRecordingInformation` with that token and confirm its tracks and UTC
   bounds. An empty or unknown token returns `ter:InvalidArgVal` with subcode
   `ter:InvalidToken`. For an event search, choose a known completed interval
   from the channel's coverage and call `GetMediaAttributes` with the same
   token and a time inside the interval. Use its `From` and `Until` to confirm
   the contiguous bounds. `EarliestRecording` and `LatestRecording` can span
   gaps.
4. Send `FindEvents` with the recording token in `Scope.IncludedRecordings`
   and the confirmed UTC bounds as `StartPoint` and `EndPoint`. Reverse those
   bounds to search newest first. Discover the archive topics with
   `GetEventProperties` and select `RecordingHistory/Recording/State` or
   `RecordingHistory/Track/State` in the ONVIF topics namespace. To query mode
   transitions, start and stop the job and select a range that includes those
   transitions. Historical fills produce track-availability transitions.

## Validation in WSL

The recording storage scenario checks the shipped profile and live RTP, the
startup archive and metadata replay, and the upgrade of a saved Video and Audio
archive. It also uses disposable three-channel catalogs to check the empty
opt-out, track filters, event searches, RTSP ranges, Active job restart, and
persistent clear. Immediate PLAY checks cover video-only UDP in both pacing
modes, all three tracks over interleaved TCP, repeat requests, concurrent
sessions, bounded gap handling, and playback after a rejected range. The
unpaced TCP check also compares RTP sampling timestamps with archive UTC and
checks timestamp fields in any RTCP Sender Reports received. The test validates
SOAP messages against the pinned ONVIF schemas.

```bash
python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /contract
```

In the Chromium/Selenium environment, the browser checks cover calendar and
timeline navigation, daylight-saving transitions, interval detail paging,
snapshot refresh, one or more channel fills, reload, and per-channel clear.

```bash
python3 unit_tests/recording_storage_browser.py --binary build/main
```

Run `python3 unit_tests/jpeg_video_smoke.py --binary build/main --contract /contract`
in the development container for JPEG decoding, encoder SOAP, file inputs and
archive conversion and replay. Prepare `/contract` with the June 2026 schemas
described in the [protocol references](NVR_PROTOCOL.md).

Run `python3 unit_tests/media_profile_lifecycle_smoke.py --binary build/main`
in the development container. The test starts the server with a disposable
topology and checks both SOAP services, restart persistence, and RTSP routing.
Pass `--contract` with the prepared June 2026 schema cache to validate the SOAP
requests and responses against the pinned WSDL and XSD.

The source build ran in the local Docker development image. An isolated
container network allowed both unicast and multicast WS-Discovery on
UDP 3702. The host-network run timed out waiting for a ProbeMatch.

The HTTP and HTTPS tunnel matrix delivered both live and archived RTP with
video, audio, and optional metadata. The replay checks used an absolute UTC
range and the `onvif-replay` feature tag. Representative SOAP responses,
faults, and event and scene metadata were checked against the pinned schemas.

The 32-channel scenario exposed 64 profiles. Thirty-two concurrent UDP
video sessions shared one encoder and reported 64 RTP/RTCP ports
(`50000–50063`). That run used 84 user CPU ticks over 8.98 seconds, including
connection setup. It also verified selective recording, paginated search,
playback in both archived intervals, and rejection of a gap-only range.

In a separate two-client TCP decode test, two 1280×720 streams used one
encoder and 0.86 server CPU seconds over 7.20 wall seconds. Changing one
GOP to force independent encoding used two encoders and 1.38 server CPU
seconds over 7.20 wall seconds. The secondary stream also decoded at
640×480 with its bundled settings. A stalled TCP reader did not interrupt
the other mount. These measurements describe the tested workload in the
development container. Windows-native discovery, LAN operation, and VMS
interoperability still require deployment checks.
