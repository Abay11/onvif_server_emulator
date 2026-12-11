# Spec Delta

## ADDED Requirements

### Requirement: Preserve device I/O fields through Media2 OSD

Media2 SHALL expose selectable device I/O fields and their running tokens through the documented emulator OSD extension. Media2 SHALL round-trip the ordered selection on a Plain OSD. Standard style and position edits that omit the extension SHALL preserve the selection. New selections SHALL reference a running port of the specified kind.

#### Scenario: Save a device I/O overlay through either interface

- **WHEN** an administrator saves a Plain overlay containing an input and a relay field in the WebUI or through the Media2 extension
- **THEN** Media2 and the WebUI read back the same selection, overlay token and source association
- **AND** a standard Media2 style-only update preserves the fields

#### Scenario: Validate a new device port selection

- **WHEN** a Media2 write adds an unknown token or uses a token of the wrong port kind
- **THEN** it returns the applicable OSD fault and preserves the existing overlay
