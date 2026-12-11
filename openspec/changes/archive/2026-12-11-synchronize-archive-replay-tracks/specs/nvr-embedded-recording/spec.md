# Spec Delta

## ADDED Requirements

### Requirement: Archive-time ordering across replay tracks

For aggregate forward archive PLAY with `Rate-Control: no`, the server SHALL transmit access units from participating tracks in nondecreasing order of their ONVIF RTP extension archive timestamps. It SHALL preserve per-track RTP order and allow transport-limited delivery faster than real time.

#### Scenario: Audio production outpaces video production

- **WHEN** a client sets up JPEG video and PCMU audio over interleaved TCP and requests an archive range with `Rate-Control: no`
- **THEN** the archive timestamps across delivered audio packets and JPEG access units are nondecreasing, with equal timestamps allowed
- **AND** both tracks deliver their complete selected footage when the client continues reading

#### Scenario: Replay a subset of tracks

- **WHEN** a recording describes several tracks and only a subset is negotiated and available in the selected span
- **THEN** delivery progresses using the participating tracks alone

#### Scenario: Replace PLAY during delivery

- **WHEN** a valid `Immediate: yes` PLAY replaces an active unpaced PLAY
- **THEN** after the successful response, subsequent RTP belongs to the new PLAY and follows its selected archive timestamps and CSeq

### Requirement: Coordinated archive replay completion

For normal completion of an unpaced forward archive PLAY, the server SHALL finish delivering all selected access units on all participating tracks before sending any RTCP BYE caused by completion of that PLAY.

#### Scenario: Audio reaches the selected end before video finishes sending

- **WHEN** the audio producer exhausts its selected range while video access units from that range remain to be sent
- **THEN** video delivery continues through its last selected access unit
- **AND** any normal-completion BYE follows the final media on the shared TCP connection

#### Scenario: A client cancels an active PLAY

- **WHEN** the client tears down or disconnects while media delivery is in progress
- **THEN** the server releases that playback's pending work and other replay sessions continue independently
