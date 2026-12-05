# Spec Delta

## MODIFIED Requirements

### Requirement: Initialize a continuous archive on first startup

With the shipped defaults and no saved archive, the emulator SHALL initialize an Active continuous recording on the main stream of every configured channel. Each recording SHALL cover the 24 hours ending at a common UTC startup time and continue from that boundary. The shipped main profile SHALL supply Video, Audio and Metadata tracks. Subsequent startups SHALL load the saved archive, preserve its track descriptors and use the normal job resume rules.

#### Scenario: Start with the shipped defaults and a fresh archive

- **WHEN** the server starts with the shipped configuration and no `recording_archive.json`
- **THEN** Recording Control reports one Active job on the main stream of each channel
- **AND** Search reports coverage starting exactly 24 hours before the shared UTC startup time and extending as recording continues, with Replay available across the startup boundary
- **AND** Recording Control and Search report matching Video, Audio and Metadata track identities for the shipped main stream
- **AND** Replay advertises and delivers the synthetic Metadata track within the saved interval

#### Scenario: Restart after an operator stops a job or clears footage

- **WHEN** the server restarts with a saved archive and the same available recording streams after an operator stopped a job or cleared footage
- **THEN** it retains the saved recording and job identities, restores the saved job mode, and preserves the effect of the clear
- **AND** startup adds no historical fill to the saved archive

#### Scenario: Start with initial archive setup disabled

- **WHEN** the configuration disables initial archive setup and no saved archive exists
- **THEN** recording starts with an empty archive ready for explicit recording control

#### Scenario: Load a recording saved before Metadata was associated

- **WHEN** a saved archive contains a Video and Audio recording and the server starts with Metadata newly associated with that recording's profile
- **THEN** the recording retains its saved recording and job tokens, track identities and historical coverage
- **AND** Search excludes that recording from queries requiring a Metadata track
