# Spec Delta

## MODIFIED Requirements

### Requirement: Immediate repositioning during archive replay

During forward archive replay, an aggregate RTSP PLAY with `Require: onvif-replay`, `Immediate: yes`, and a valid absolute `Range: clock=...` SHALL replace the current PLAY on the same established RTSP session and negotiated transports. The server SHALL select the start using the archive coverage rules and return RTSP `200 OK` with the request's CSeq, the existing Session, and RTP-Info for the new playback. The replacement SHALL honor `Rate-Control: no`.

#### Scenario: Jump during UDP video playback

- **GIVEN** a client is receiving replay video over UDP from a recording with Video, Audio, and Metadata, with only Video set up
- **WHEN** the client sends a second PLAY with `Immediate: yes` and an open UTC range beginning five seconds after the original start, after playback has already passed that point
- **THEN** the server returns `200 OK` and replaces the running playback without waiting for the original range to end or requiring another SETUP or a PAUSE
- **AND** video resumes at the synchronization point for the new UTC start using the same session and UDP ports

#### Scenario: Jump during UDP video playback with rate control disabled

- **GIVEN** a recording advertises Video, Audio, and Metadata, and a client has set up only Video over UDP and started a forward PLAY with `Rate-Control: no`
- **WHEN** the client has received footage past the target and sends a second PLAY on the same session with `Rate-Control: no`, `Immediate: yes`, and an open clock range starting at the target
- **THEN** the server returns `200 OK` with `Rate-Control: no`, the existing Session, the matching CSeq, and RTP-Info for Video
- **AND** video starts at the selected synchronization point on the negotiated UDP ports without waiting for the first range to end or requiring another SETUP or a PAUSE

#### Scenario: Jump into a gap with footage later in the range

- **WHEN** a client sends an immediate PLAY with a start in a gap and a bounded range that includes the next fragment
- **THEN** playback begins at that fragment's first synchronization point and ends by the earlier of the fragment boundary and the requested end

#### Scenario: Reject an immediate PLAY with no footage

- **WHEN** a client sends an immediate PLAY with a valid clock range containing no footage
- **THEN** the server returns `457 Invalid Range` and the existing playback continues with its original archive timing and PLAY sequence

### Requirement: RTP discontinuity after immediate repositioning

For each RTP track set up in the replay session, the first packet of the replacement PLAY SHALL carry the ONVIF replay RTP extension with the discontinuity bit set, a synthesized NTP timestamp for the newly selected archive point, and the low byte of the replacement PLAY's CSeq. Subsequent replay extension timestamps SHALL follow the new segment and carry the replacement sequence byte.

#### Scenario: Observe the new segment on interleaved tracks

- **WHEN** a client with multiple interleaved tracks set up sends a valid immediate PLAY
- **THEN** each track switches to its corresponding new archive time with the new CSeq byte and the first packet on that track has `D=1`
- **AND** the response's per-track RTP-Info identifies the new playback and queued old RTP is never stamped as part of the new segment

#### Scenario: Repeat an immediate PLAY

- **WHEN** the client sends another valid immediate PLAY with the same range and a different CSeq
- **THEN** each track delivers a fresh segment with a new first-packet discontinuity and the latest PLAY's sequence byte

#### Scenario: Observe RTP timing after a jump with rate control disabled

- **WHEN** a forward replacement PLAY uses `Rate-Control: no`
- **THEN** the sequence number and RTP timestamp in each RTP-Info entry identify the first packet of the replacement segment on that track
- **AND** the first packet carries `D=1`, the selected archive time, and the low byte of the replacement PLAY's CSeq
- **AND** RTP timestamps reflect synthetic archive sampling times at each track's RTP clock rate, independently of delivery speed
