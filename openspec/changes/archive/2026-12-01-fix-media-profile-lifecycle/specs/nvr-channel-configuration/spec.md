## ADDED Requirements

### Requirement: Shared persistent media profile lifecycle

Media and Media2 SHALL operate on one persistent profile inventory with unique profile tokens and one enforced profile capacity. Authorized clients SHALL be able to create and delete non-fixed profiles through either service using its own request and response schema. Successful creation and deletion SHALL be visible immediately through both services and remain effective after restart.

#### Scenario: Create an empty Media profile

- **WHEN** an authorized client sends Media `CreateProfile` with a valid name and either a unique client token or no token
- **THEN** the response contains a `trt:Profile` of type `tt:Profile` with that name, `fixed="false"`, the requested or server-generated token, and no attached configurations
- **AND** Media `GetProfile` and Media2 `GetProfiles` can retrieve the same profile by that token before and after restart

#### Scenario: Create through Media2 and delete through Media

- **WHEN** an authorized client creates a profile through Media2 with valid optional configuration references
- **THEN** Media2 returns the assigned token and Media reads the same profile and its applicable attachments
- **AND** Media `DeleteProfile` accepts that token and the profile is absent from both services after deletion and restart

#### Scenario: Delete through Media2 using a Media token

- **WHEN** an authorized client deletes a non-fixed profile through Media2 using the token assigned through Media
- **THEN** neither service lists the profile and profile-specific operations return their unknown-profile fault
- **AND** the audio configurations formerly attached to the profile remain in the shared catalog

#### Scenario: Reject an invalid lifecycle operation

- **WHEN** a client attempts Media creation with a duplicate token, creation through either service at the advertised capacity, or deletion of an unknown or fixed profile
- **THEN** the service returns the applicable fault, including `ProfileExists` for the duplicate Media token, `MaxNVTProfiles` at capacity, `NoProfile` for the unknown profile, and `DeletionOfFixedProfile` for the fixed profile
- **AND** both services show the same prior inventory and saved associations

#### Scenario: Open a profile slot

- **WHEN** an authorized client deletes a non-fixed profile at capacity through either service
- **THEN** a client can use the freed slot through the other service
- **AND** the advertised maximum is the same through both services and is at least the number of profiles loaded at startup

### Requirement: Shared audio associations and use counts

Media and Media2 SHALL expose the same persisted audio configuration identities, values and profile associations where represented by their respective schemas. Audio use counts SHALL equal the number of profiles referencing each configuration. Successful writes through either service SHALL update the shared state before success is returned. Rejected writes SHALL preserve the previous active and saved state.

#### Scenario: Associate audio with a new profile across services

- **WHEN** an authorized client creates an empty profile through Media and attaches a compatible audio configuration through Media2, or creates through Media2 and attaches through Media
- **THEN** the first attachment assigns its channel and both services report the same association and updated use count
- **AND** compatible queries exclude configurations owned by other channels after assignment
- **AND** an incompatible or unauthorized mutation returns the applicable SOAP fault without changing the saved or active profile

#### Scenario: Repeat and replace a forward audio attachment

- **WHEN** an authorized client adds the same compatible audio source or encoder configuration to a profile twice through either service and then replaces it through the other with a different compatible configuration of the same type
- **THEN** the second identical add leaves the use count unchanged
- **AND** the replacement decrements the former configuration's use count by one and increments the new configuration's use count by one in both services

#### Scenario: Remove associations without deleting configurations

- **WHEN** an authorized client removes an audio association or deletes a non-fixed profile that references audio configurations
- **THEN** both services report one fewer reference to each affected configuration while the configurations remain available
- **AND** after restart, any surviving profile retains its token, remaining associations and previously assigned channel

#### Scenario: Read back a cross-service setting change

- **WHEN** an authorized client changes a supported audio source, encoder, output or decoder setting through either service
- **THEN** both services report equivalent updated settings using their own field and encoding representations
- **AND** all referring profiles reflect the new values without a change to their association tokens or use counts
- **AND** a persisted update remains effective after restart

### Requirement: Audio encoder options reflect the selected configuration

Media and Media2 SHALL return audio encoder options that reflect the request's selectors and use each service's encoding representation.

#### Scenario: Query options for a profile with an attached audio encoder

- **WHEN** a client requests audio encoder options with only `ProfileToken` and the profile has an audio encoder attached
- **THEN** the service returns only settings that can be applied to the attached encoder through `SetAudioEncoderConfiguration`
- **AND** compatible configuration queries continue to expose alternative encoder tokens for attachment

#### Scenario: Query options before attaching an audio encoder

- **WHEN** a client requests audio encoder options with only `ProfileToken` and the profile has no audio encoder attached
- **THEN** the service returns the options of the available encoder configurations compatible with the profile

#### Scenario: Query a configuration or device-wide options

- **WHEN** a client requests audio encoder options with `ConfigurationToken`
- **THEN** the service returns options for the selected configuration, subject to compatibility with any supplied `ProfileToken`
- **AND** a request with neither selector returns device-wide options
