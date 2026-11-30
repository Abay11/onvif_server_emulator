# ONVIF audio backchannel

An enabled channel can receive mono talkback on an existing live profile URI.
Attach both its AudioOutput and AudioDecoder configurations in the channel
editor or through Media or Media2. The editor activates routing after restart.
SOAP attachment and output-level changes apply to new RTSP sessions on the same
URI.

## Talkback on a new container

The bundled configuration enables both live profiles on first startup and
writes WAV captures to `/tmp` inside the container. Both bundled
`channels.config` and `media_profiles.config` declare matching AudioOutput and
AudioDecoder tokens. The server uses `channels.config` for the active topology.

To change the destination or profile selection, sign in to `/admin/`, open
**NVR Channels**, and expand the channel's **Audio Output** settings. Save your
changes and use **System → Restart application**. For persistent settings and
captures, mount a writable configuration directory and a separate capture
directory.

In the client, use the profile URI returned by Media or Media2 `GetStreamUri`.
The fixed `/Live&HighStream` and `/Live&LowStream` aliases are forward-only.
When launching the root Compose file with a locally built image, set
`ONVIF_IMAGE=osrv-image:latest`. The default Compose image is the published one.

## Negotiation and ownership

Send `Require: www.onvif.org/ver20/backchannel` on DESCRIBE, SETUP, PLAY, and
TEARDOWN. The tagged SDP offers a single client-to-emulator audio track
(`a=sendonly`) with PCMU (0), PCMA (8), and G726-16, G726-24, G726-32 and
G726-40 (98–101) at an 8000 Hz RTP clock rate. Forward tracks use
`a=recvonly` in the tagged SDP. An ineligible live URI returns 551 with the
tag in `Unsupported`. An ordinary DESCRIBE returns the forward tracks.

SETUP of the receive track reserves the channel. A competing SETUP receives
453 even if it targets another profile of the same channel. A single session
can both send and receive. Client audio starts after the PLAY response.
Unicast UDP and RTSP-interleaved TCP work on the RTSP listener. Interleaving
also works over the existing paired HTTP/HTTPS tunnel endpoints. Replay
continues to use its separate RTSP URI.

Each tagged session has its own receive state and destination. Synthetic
profiles can still share their encoded video before RTP payloading. TEARDOWN,
disconnect, timeout and orderly server shutdown close the receive destination
and release ownership.

## Destinations

Use the channel editor or edit a copy of `channels.config`. In file mode, use
an existing writable directory. The file becomes visible with its final
extension after the session closes. Completed names contain the channel token
and a unique suffix. Raw files are signed 16-bit little-endian mono PCM at
8000 Hz. WAV files wrap the same PCM. MP3 files are mono encoded audio. The
output level scales PCM amplitude from mute (0) to unity (100).

In Docker, bind-mount the capture directory and enter its container path in the
editor. For example, add `-v "$(pwd)/captures:/captures"` to the emulator's
`docker run` command and set the Audio Output directory to `/captures`.
The emulator process needs permission to create and publish files there.

Speaker mode uses the default audio device visible to GStreamer. On a Linux
desktop, expose the user's audio session socket and run the emulator with
access to it. On WSL2 with WSLg, a PulseAudio socket is commonly available as
`/mnt/wslg/PulseServer`. For a container in that environment, add
`-v /mnt/wslg/PulseServer:/run/osrv-pulse` and
`-e PULSE_SERVER=unix:/run/osrv-pulse`. The audio server must accept the
container user's connection. Plain headless WSL2 and Docker installations may
lack a default playback device. Captures can be verified independently of
desktop playback.

The receive path uses existing GStreamer base/good/ugly and gst-libav packages.
G.726 payloads use RFC 3551 packing on the wire. The emulator explicitly
reorders the codewords for `avdec_g726` because GStreamer 1.26.2's RTP
depayloader gave different PCM for valid 24 and 40 kbps reference packets.
See [dependencies](DEPENDENCIES.md) and [distribution](DISTRIBUTION.md) for
codec and image obligations.

Run `python3 unit_tests/rtsp_backchannel_smoke.py --binary build/main` in the
Docker dev environment. Add `--session-timeout` to wait for an inactive session
to expire and `--speaker` when the default device is accessible.
For SOAP schema checks, prepare an external cache with
`python3 experiments/rtsp_metadata/contract.py /tmp/osrv-backchannel-contract --prepare --release 26.06`
and pass `--contract /tmp/osrv-backchannel-contract` to the smoke test.

## Protocol references

- [ONVIF Streaming 26.06, §5.3](https://www.onvif.org/specs/stream/ONVIF-Streaming-Spec.pdf)
- [ONVIF Media 24.12, §5.2 and §5.11–5.15](https://www.onvif.org/specs/2412/ONVIF-Media-Service-Spec-v2412.pdf)
- [ONVIF Media2 26.06, §5.1–5.3](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf)
- [ONVIF DeviceIO 22.06, §4 and §5.4](https://www.onvif.org/specs/2206/ONVIF-DeviceIo-Service-Spec-v2206.pdf)
- [Pinned Media, Media2, Device and DeviceIO WSDLs and shared schemas](https://github.com/onvif/specs/tree/26.06/wsdl)
- [RFC 3551, §4.5.4 and §4.5.14](https://www.rfc-editor.org/rfc/rfc3551.html)
