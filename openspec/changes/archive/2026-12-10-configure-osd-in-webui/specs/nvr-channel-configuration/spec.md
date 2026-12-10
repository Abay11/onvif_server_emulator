# Spec Delta

## ADDED Requirements

### Requirement: Manage live OSDs from NVR Channels

The NVR Channels page SHALL let an administrator select an active channel and video source configuration, see which live profiles use it, and list, create, edit, and delete its overlays, including bundled defaults. An update SHALL retain the assigned OSD token and source association.

#### Scenario: Edit a configuration shared by two streams

- **WHEN** an administrator selects a source configuration shared by the main and secondary profiles and edits a bundled overlay
- **THEN** the panel identifies both profiles and the saved overlay retains its token and source configuration
- **AND** profiles that use a different source configuration retain their own overlays

#### Scenario: Select a source from the active topology

- **WHEN** the administrator opens Live video OSD after saving topology changes that require restart
- **THEN** the panel offers the running device's video source configurations under their active channels
- **AND** changes in a topology draft saved for restart are excluded until activation

#### Scenario: Select an unused source configuration

- **WHEN** a valid source configuration has no live profile attached
- **THEN** the administrator can still manage its overlays and the panel shows that no active live profile uses it

#### Scenario: Leave an unsaved overlay draft

- **WHEN** an administrator changes an overlay and attempts to navigate away, reload, or switch the selection in a way that would discard the draft
- **THEN** the WebUI asks for confirmation and keeps the draft intact if the administrator cancels

### Requirement: Offer the implemented Media2 OSD options

The editor SHALL expose the settings and capacity supported by Media2 for the selected source configuration and display the values of existing overlays. Controls SHALL follow the selected type and placement. OSD creation and updates SHALL enforce the same supported values and capacity as Media2.

#### Scenario: Configure plain text and placement

- **WHEN** an administrator creates or edits a Plain OSD
- **THEN** the editor supports literal text, font family and size, foreground and background RGB values with independent transparency, all supported corner positions, and Custom X/Y coordinates
- **AND** the administrator can select, reorder, and clear the available Channel, Stream, PTZ coordinates, and PTZ operation fields

#### Scenario: Configure the clock

- **WHEN** an administrator edits a Date, Time, or DateAndTime OSD
- **THEN** the editor offers the applicable date and time formats, shared text styling, and placement controls
- **AND** the clock uses the same UTC time and format as an equivalent OSD created through Media2

#### Scenario: Configure a local image

- **WHEN** the source options include installed PNG assets
- **THEN** the administrator can create or edit an Image OSD by choosing one of those assets and setting its placement
- **AND** the selected asset is returned by Media2 as the corresponding device URI

#### Scenario: Load an empty asset catalog

- **WHEN** no PNG assets are available for the source
- **THEN** the editor offers the supported text types and shows that Image is unavailable

#### Scenario: Reach a capacity limit

- **WHEN** a creation or type change would exceed the total or the applicable type limit
- **THEN** the panel shows the limit and the rejected operation leaves all committed overlays intact
- **AND** editing or deleting existing overlays remains available at capacity

### Requirement: Share persisted live OSD state with Media2

The WebUI and Media2 SHALL read and write the same OSD catalog. A successful WebUI edit SHALL persist before acknowledgement, take effect in current RTSP sessions that use the selected source configuration without restarting the emulator, and survive restart.

#### Scenario: Read and update through either interface

- **WHEN** an authorized Media2 client creates or updates an overlay
- **THEN** reloading the WebUI panel shows that overlay with its current settings and token
- **AND** after the administrator edits or deletes it, Media2 queries reflect the committed result

#### Scenario: Render and persist an OSD change

- **WHEN** the administrator saves an overlay on a source configuration used by an open live stream
- **THEN** subsequent frames in that session reflect the change and the saved configuration is available after restart
- **AND** deleting the last overlay leaves the configuration empty after restart

### Requirement: Protect live OSD administration writes

OSD administration reads and writes SHALL require an enabled administrator's WebUI session. Writes SHALL require a same-origin JSON request. The server SHALL reject stale revisions, unsupported values, invalid source or overlay selections, and failed saves while preserving the last committed settings. The editor SHALL retain a failed draft and identify the reason.

#### Scenario: Save after a concurrent Media2 edit

- **WHEN** a Media2 client edits the selected source's overlays after the administrator loaded them and the administrator submits the older revision
- **THEN** the WebUI reports a conflict and keeps the draft available for review
- **AND** the newer Media2 state remains committed and visible on reload

#### Scenario: Reject an invalid request or failed persistence

- **WHEN** a request references an unknown or mismatched source, uses unsupported values, or cannot be persisted
- **THEN** the administration API reports the applicable reason and Media2 and live rendering continue using the last committed overlays

#### Scenario: Reject an unauthenticated or cross-origin write

- **WHEN** a caller without an enabled administrator's session accesses the administration API or an authenticated caller submits a cross-origin mutation
- **THEN** the request is rejected without changing the catalog, regardless of the SOAP authentication mode
