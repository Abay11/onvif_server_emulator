# Media2 on-screen display

Media2 supports `GetOSDs` and `GetOSDOptions` for the `READ_MEDIA` access
class and `CreateOSD`, `SetOSD`, and `DeleteOSD` for `ACTUATE`. Device
`GetServices` and Media2 `GetServiceCapabilities` advertise `OSD="true"` and
`TemporaryOSDText="false"`. `GetOSDs` accepts an optional OSD token or
video source configuration token, with the OSD token taking precedence.
`GetOSDOptions` requires the video source configuration token, such as
`VideoSrcConfigToken0` in the bundled catalog.

The implementation uses [ONVIF Media2 26.06 §5.9 and §5.14](https://www.onvif.org/specs/2606/ONVIF-Media2-Service-Spec-v2606.pdf#page=26),
the [pinned Media2 WSDL](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver20/media/wsdl/media.wsdl),
and [ONVIF 25.12 shared types](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/onvif.xsd)
with its [common schema](https://github.com/onvif/specs/blob/68ee1b540a40f848c9599eba2c55b87547c588d6/wsdl/ver10/schema/common.xsd).

## Standard options

- Each source configuration supports eight OSDs total, up to six of each text
  subtype and up to two images when a local asset catalog is available.
- Text subtypes are `Plain`, `Date`, `Time`, and `DateAndTime`. Date and time
  come from the emulator's local wall clock. `yyyy-MM-dd`, `MM/dd/yyyy`, and `dd/MM/yyyy`
  select the date field order and separators. `HH:mm:ss` selects 24-hour time.
  `hh:mm:ss tt` selects 12-hour time with an AM/PM suffix.
- Supported font sizes are 8 to 96 pixels. Foreground and background use the
  ONVIF RGB color space with component values from 0 to 255. Transparency
  ranges from 0 (opaque) to 255 (invisible), independently for each color.
- Four corner positions place the overlay with a small inset. `Custom`
  positions the overlay's top-left corner in the source configuration window
  scaled to the delivered frame. Both coordinates range from -1 to 1, with
  positive X right and positive Y up. Placement is clamped to the frame.

The device assigns the token on creation. A later update keeps that token and
source association. SOAP returns `NoConfig` for an unknown selected OSD or
options source, `MaxOSDs` when creation exceeds capacity, and `ConfigModify`
for unsupported settings or a failed save.

Administrators can manage the same overlays and options under **NVR Channels →
Live video OSD** in the [administration WebUI](WEB_UI.md#live-video-osd).
The emulator uses its process's `TZ` setting or the system zone visible in
WSL or inside its container. The selected zone supplies the applicable UTC
offset and daylight saving rules.
The [Docker launch examples](../README.md#run-a-locally-built-docker-image)
pass the Docker host's zone to the process.

## Emulator text extensions

The emulator namespace is `urn:osrv:osd:1`. Its `FontFamily` and repeated
`Field` elements in `tt:TextOption/tt:Extension` advertise DejaVu Sans and
the dynamic fields.

In `tt:TextString/tt:Extension`, write `osd:FontFamily` to select the font
and `osd:Fields` containing zero or more `osd:Field` elements to select dynamic
content on a `Plain` OSD. Fields appear in the requested order after any
literal `PlainText` prefix.

| Field | Display |
| --- | --- |
| `Channel` | One-based position of the profile's channel in the topology |
| `Stream` | One-based position among video-capable profiles on the channel |
| `PtzCoordinates` | Sampled pan, tilt, and zoom for the profile's PTZ node |
| `PtzOperation` | Tour and spot during travel or dwell, active preset recall, or axis movement |

Profiles without PTZ omit the PTZ values. Idle nodes omit the operation field.
Profile names have no effect on numbering. The high and low manual aliases use
the first two video-capable profiles of the first video-capable channel. Both
aliases use the first profile when that channel has only one.

To update the standard style and position while keeping the emulator settings,
send `SetOSD` with the extension elements omitted and retain the `Plain` type.
An empty `osd:Fields` clears the dynamic content so `PlainText` is displayed
literally.

### Device I/O status

On a Plain OSD, the **Device I/O status** picker lists the running inputs and
relays for every video source configuration. Select ports and move them into
display order. The overlay displays device I/O after the other dynamic fields.
An input shows Active or Inactive and a relay shows Open or Closed. The text
follows device state on the open stream.

Media2 `GetOSDOptions` advertises available `osd:Port` elements in
`tt:TextOption/tt:Extension`. Supply the ordered selections in
`tt:TextString/tt:Extension/osd:Ports` using one `osd:Port` per selection.
Each element has a `Kind` attribute (`DigitalInput` or `RelayOutput`) and a
`Token` attribute from the active inventory. An empty `osd:Ports` clears the
selection. Omit `osd:Ports` from standard style or position edits to preserve it.

A saved port reference survives count reductions and displays as Unavailable
after the port is retired. Remove or replace it in the editor. New bindings
must use a running token of the specified kind.

## Local images and storage

Install PNG files in `osd_images/` under the configuration directory and map
stable IDs to filenames in the `assets` object of `osd.config`. Assets can be up
to 2 MiB and 1024 pixels per axis. Options expose each PNG's advertised device
URI, and a client can use the URI in `tt:Image/tt:ImgPath` when creating an image
OSD. Deleting the OSD hides the image. An empty asset catalog disables the Image
type. To remove an in-use asset from configuration, delete its overlays first.
Image URIs support GET. The emulator omits `FormatsSupported` because the
assets are installed locally and clients cannot upload them over ONVIF.

The first successful mutation atomically saves the new catalog to
`osd_state.json`. With a saved catalog, even an empty one, the server restores
its entries across restart. In the absence of a saved catalog, `osd.config`
supplies the startup overlays. The bundled configuration seeds the date/time,
PTZ coordinates, and PTZ operation overlays and offers one selectable PNG.

Composition runs before JPEG encoding for synthetic, file-backed, and manual
alias live streams. Accepted changes reach existing RTSP sessions. The
compositor uses Cairo and Pango with DejaVu Sans. See [the build guide](../BUILD.md)
for dependencies and validation commands.
