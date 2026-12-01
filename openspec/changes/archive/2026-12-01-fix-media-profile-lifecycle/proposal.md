# Proposal

## Why

Media lacks `CreateProfile` and `DeleteProfile`, so clients using that service cannot create or remove profiles. Both Media and Media2 need to expose the same profile lifecycle and reflect changes to shared audio configurations and use counts.

## What Changes

- Add persistent profile creation and deletion to Media (`ver10`), including optional client-assigned tokens, the service's response shapes, and operation-specific SOAP faults.
- Use one profile inventory, configuration catalog, and capacity policy for Media and Media2. Profile associations, configuration values and audio use counts reflect successful writes through either service.
- Verify profile lifecycle, forward audio attachment and replacement, and audio output and decoder configuration through both service endpoints. Exclude AAC-specific cases.
- Scope profile-only encoder options to the attached encoder when present, so clients can apply the advertised settings to it. Verify the behavior for explicit configuration selectors and profiles awaiting an attachment.

## Capabilities

### New Capabilities

### Modified Capabilities

- `nvr-channel-configuration` covers the shared persistent Media profile lifecycle and cross-service behavior of profile and audio configuration changes.

## Impact

- Media and Media2 SOAP handlers, the shared profile manager and persistence path, profile capabilities, and profile-dependent RTSP route updates.
- SOAP contract and persistence coverage, WSL development build and network checks.
