# Spec Delta

## Purpose

Allow ONVIF Media v1 clients to discover active video source configurations, retrieve their supported options, and persist supported edits.

## ADDED Requirements

### Requirement: List Media v1 video source configurations

The Media v1 service SHALL accept an empty SOAP 1.2 `GetVideoSourceConfigurations` request with `READ_MEDIA` access and return HTTP 200 with a Media v1 `GetVideoSourceConfigurationsResponse` containing one `Configurations` element of type `tt:VideoSourceConfiguration` per active catalog entry.

#### Scenario: List configurations across active channels

- **WHEN** an authorized client sends the empty operation using the Media v1 default XML namespace to `/onvif/media_service`
- **THEN** the response lists every active configuration exactly once, including entries without a profile attachment
- **AND** each item preserves the configuration token, name, and bounds and carries a `SourceToken` returned by Media v1 `GetVideoSources`

#### Scenario: List an empty catalog

- **WHEN** an authorized client lists an active catalog with zero video source configurations
- **THEN** the service returns HTTP 200 with an empty `GetVideoSourceConfigurationsResponse`

### Requirement: Look up a Media v1 video source configuration

The Media v1 service SHALL accept `GetVideoSourceConfiguration` with a `ConfigurationToken` and `READ_MEDIA` access. It SHALL return the matching `tt:VideoSourceConfiguration` in the Media v1 `Configuration` element or return a SOAP Sender fault with `ter:InvalidArgVal` and nested `ter:NoConfig` for an unknown token.

#### Scenario: Retrieve a listed configuration

- **WHEN** an authorized client passes a configuration token from the list to `GetVideoSourceConfiguration`
- **THEN** the service returns HTTP 200 with one configuration matching the listed entry for the same active state

#### Scenario: Retrieve an unknown configuration

- **WHEN** an authorized client sends a well-formed configuration token absent from the active catalog
- **THEN** the response is a SOAP Sender fault with `ter:InvalidArgVal` and nested `ter:NoConfig`

### Requirement: Report current video source configuration usage

Both Media v1 video source configuration reads SHALL report `UseCount` as the number of active profiles currently referencing the configuration.

#### Scenario: Read usage after a profile attachment changes

- **WHEN** a profile attaches or removes a video source configuration and the change is committed
- **THEN** list and token lookup both report the updated reference count, including zero for an unreferenced configuration

### Requirement: Query Media v1 video source configuration options

The Media v1 service SHALL expose `GetVideoSourceConfigurationOptions` with `READ_MEDIA` access. It SHALL accept optional `ConfigurationToken` followed by optional `ProfileToken` and return one Media v1 `Options` element of type `tt:VideoSourceConfigurationOptions`. Options SHALL reflect the available physical inputs and capture geometry for the requested scope.

#### Scenario: Query a configuration through HTTP Digest

- **WHEN** an authorized client sends the operation with the Media v1 default namespace, a known configuration token, and no SOAP action parameter
- **THEN** the service returns HTTP 200 with the available source token and fixed capture bounds for that configuration

#### Scenario: Select options by profile or device

- **WHEN** an authorized client supplies only a valid profile token, both compatible tokens, or neither token
- **THEN** the service returns options compatible with the profile, options for the requested configuration compatible with the profile, or device-wide options, respectively
- **AND** configuration-specific options contain settings accepted by Set for that configuration

#### Scenario: Reject invalid option selectors

- **WHEN** an authorized client supplies an unknown configuration token, an unknown profile token, or an incompatible pair of existing tokens
- **THEN** the service returns a SOAP Sender fault with `ter:InvalidArgVal`
- **AND** the fault includes `ter:NoConfig` for an unknown configuration or `ter:NoProfile` for an unknown profile

### Requirement: Persist supported Media v1 video source configuration updates

The Media v1 service SHALL expose `SetVideoSourceConfiguration` with `ACTUATE` access. It SHALL take one `Configuration` of type `tt:VideoSourceConfiguration` followed by the required boolean `ForcePersistence`. It SHALL persist a supported update before returning HTTP 200 with an empty `SetVideoSourceConfigurationResponse`, for either boolean value.

#### Scenario: Rename a stored video source configuration

- **WHEN** an authorized client submits a valid new `Name` for an existing configuration with its supported source token and fixed bounds
- **THEN** readback shows the committed name immediately and after restart
- **AND** the configuration identity, source association, profile attachments and live reference count are preserved

#### Scenario: Reject an unsupported update

- **WHEN** an authorized client submits an unknown configuration token or requests an unsupported source, capture rectangle, or option
- **THEN** the service returns a SOAP Sender fault with `ter:InvalidArgVal` and the applicable nested `ter:NoConfig` or `ter:ConfigModify`
- **AND** the active and saved configurations retain their previous values

#### Scenario: Reject a conflicting or unsaved update

- **WHEN** a requested update conflicts with another use of the configuration, or saving the proposed update fails
- **THEN** the service returns a SOAP fault and retains the previous active and saved configuration
- **AND** a conflict with another use returns SOAP Receiver with `ter:Action` and nested `ter:ConfigurationConflict`

#### Scenario: Deny an update to a read-only user

- **WHEN** a client with only `READ_MEDIA` access attempts Set
- **THEN** the service denies the request without changing the active or saved configuration
