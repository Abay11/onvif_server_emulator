# onvif-media2-osd Specification

## Purpose

Let ONVIF Media2 clients discover, create, configure and remove the overlays rendered on live video for a video source configuration.

## Requirements

### Requirement: Discover Media2 OSD support and options

The emulator SHALL support the five Media2 OSD operations under ONVIF Media2 26.06 §5.9. Its Media2 capability advertisement SHALL reflect the available operations. `GetOSDOptions` SHALL report the supported types, positions, settings and capacity for the requested video source configuration.

#### Scenario: Discover the OSD contract

- **WHEN** a client reads Media2 service capabilities, including through Device `GetServices` with capabilities requested, and queries options for a valid video source configuration
- **THEN** it sees consistent OSD capability values and receives the configuration's applicable total and per-type limits, position options, text options and any available image options
- **AND** the service accepts combinations of advertised settings applicable to the selected type, subject to the advertised capacities

#### Scenario: Query an unknown configuration

- **WHEN** an authorized client calls `GetOSDOptions` with an unknown video source configuration token
- **THEN** the service returns the Media2 `NoConfig` fault

### Requirement: Manage OSDs by video source configuration

The service SHALL associate each OSD with one existing video source configuration. `CreateOSD` SHALL assign a stable OSD token and enforce the advertised limits. `SetOSD` SHALL update the named OSD while retaining its token and source association. `DeleteOSD` SHALL remove any existing OSD, including a bundled default.

#### Scenario: Create, discover, edit and delete an overlay

- **WHEN** a permitted client creates a text OSD on a valid configuration and updates its text and position
- **THEN** a query by OSD token returns that OSD with its updated values
- **AND** a query by configuration token returns OSDs associated with that configuration, while an unfiltered `GetOSDs` returns the complete catalog
- **AND** after deletion, querying the deleted token returns `NoConfig`

#### Scenario: Reject invalid and unauthorized writes

- **WHEN** a caller lacks the Media2 access class, exceeds an advertised capacity, attempts to change an OSD's source association, supplies an unsupported setting or addresses an unknown OSD
- **THEN** the service returns the applicable Media2 or authorization fault and leaves saved and displayed OSDs as they were before the request

### Requirement: Configure text, style and placement

The service SHALL support `Plain`, `Date`, `Time` and `DateAndTime` with advertised formats, font sizes, foreground and background colors, transparency, corner positions and normalized custom positions. It SHALL expose supported font families and selectable PTZ, channel and stream fields through documented emulator extensions.

#### Scenario: Configure plain text with standard options

- **WHEN** a client configures a plain text OSD using advertised colors, transparency, size and position
- **THEN** the values read back through Media2 correspond to the style and placement used on live video
- **AND** plain text configured through the standard fields is displayed literally

#### Scenario: Configure dynamic text through extensions

- **WHEN** a client selects an advertised font family and dynamic channel or stream fields
- **THEN** the extension settings are returned with the OSD and reflected in live video
- **AND** an ordinary Media2 client can list the OSD, edit its standard style and position, and delete it

### Requirement: Select and remove local image overlays

When configured local PNG assets are available for a source, `GetOSDOptions` SHALL advertise `Image` and the selectable device image URIs. The service SHALL accept advertised image references for image OSDs and map them to the configured assets. A source without available image assets SHALL omit image support from its options.

#### Scenario: Enable and disable an image

- **WHEN** a client creates an image OSD using an advertised URI
- **THEN** the chosen image appears in the configured position
- **AND** deleting that OSD removes the image from the live video

#### Scenario: Reference an unlisted image

- **WHEN** a client tries to use an image URI absent from that source's OSD options
- **THEN** the service faults without altering its OSDs

### Requirement: Persist the catalog and bootstrap default OSDs

The emulator SHALL persist successful OSD changes and restore the saved catalog on restart. A clean startup with the bundled configuration SHALL seed a date/time OSD and, where PTZ is available, independent overlays for PTZ coordinates and active PTZ status.

#### Scenario: Discover and remove bundled overlays

- **WHEN** the server starts with the bundled configuration and no saved OSD catalog
- **THEN** the bundled overlays are returned with OSD tokens that support ordinary read, edit and delete operations

#### Scenario: Restart with an empty saved catalog

- **WHEN** a client deletes all OSDs and restarts the server
- **THEN** the affected video stays free of OSD and no bundled overlays are recreated

#### Scenario: Reject a failed durable write

- **WHEN** a valid OSD mutation cannot be saved
- **THEN** the operation faults and both Media2 reads and live rendering continue using the last committed settings

### Requirement: Preserve device I/O fields through Media2 OSD

Media2 SHALL expose selectable device I/O fields and their running tokens through the documented emulator OSD extension. Media2 SHALL round-trip the ordered selection on a Plain OSD. Standard style and position edits that omit the extension SHALL preserve the selection. New selections SHALL reference a running port of the specified kind.

#### Scenario: Save a device I/O overlay through either interface

- **WHEN** an administrator saves a Plain overlay containing an input and a relay field in the WebUI or through the Media2 extension
- **THEN** Media2 and the WebUI read back the same selection, overlay token and source association
- **AND** a standard Media2 style-only update preserves the fields

#### Scenario: Validate a new device port selection

- **WHEN** a Media2 write adds an unknown token or uses a token of the wrong port kind
- **THEN** it returns the applicable OSD fault and preserves the existing overlay
