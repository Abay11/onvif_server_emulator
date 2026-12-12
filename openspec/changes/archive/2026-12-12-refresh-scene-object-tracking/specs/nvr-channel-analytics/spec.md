# Spec Delta

## ADDED Requirements

### Requirement: Scene analytics enabled in shipped metadata configurations

The shipped `MetadataToken0` and `MetadataToken1` metadata configurations SHALL enable scene analytics. The shipped channel catalog SHALL expose scene analytics on the main profile's live RTSP metadata track at startup.

#### Scenario: Receive scene metadata on first startup

- **WHEN** the server starts with the shipped channel catalog and a client opens the main profile's live RTSP metadata track without changing metadata settings
- **THEN** the client receives ObjectTracker scene frames
- **AND** Media and Media2 report `tt:Analytics=true` for both shipped metadata configurations

### Requirement: Live ObjectTracker geometry updates

For an active synthetic track, live RTSP metadata selecting ObjectTracker SHALL receive fresh scene observations at a nominal 200 ms interval, independently of the Line Detector interval. Observations SHALL use the same ObjectId for the object's lifetime, carry the UTC sample time, and describe the current normalized bounding box and center.

#### Scenario: Follow a moving object with the default detector interval

- **GIVEN** a live profile with analytics metadata enabled and ObjectTracker selected, and the Line Detector interval set to 30 seconds
- **WHEN** a client receives observations during a moving portion of the synthetic track between Line Detector samples
- **THEN** it receives successive `tt:Frame` observations with `Source="ObjectTracker"` and increasing `UtcTime` at the nominal tracker cadence
- **AND** the same ObjectId appears with distinct bounding boxes and corresponding centers within that interval

#### Scenario: Keep tracking with automatic Line Detector notifications disabled

- **WHEN** automatic Line Detector notifications are disabled for a channel while a client receives its ObjectTracker metadata
- **THEN** fresh tracker observations continue at the nominal cadence and automatic Line Detector notifications are suppressed for that channel

#### Scenario: Apply live metadata profile selection

- **WHEN** profiles for different sources or analytics configurations receive live metadata, and one profile excludes ObjectTracker
- **THEN** each eligible profile receives tracker observations scoped to its own source and analytics configuration, and the excluded profile receives zero ObjectTracker frames

### Requirement: Independent tracker publication and rule sampling

Additional ObjectTracker observations SHALL leave the configured detector schedules and manual trigger behavior intact. When a line-crossing notification is produced for an observation delivered by ObjectTracker, the notification and frame SHALL use the same ObjectId and sample UtcTime.

#### Scenario: Sample configured rules while live tracker observations continue

- **WHEN** a channel with active tracking reaches its configured automatic rule sample or an administrator manually runs its Line Detector
- **THEN** the rule sample is evaluated once through its existing trigger path
- **AND** any resulting line-crossing notification carries the ObjectId and UtcTime of the corresponding tracker frame
- **AND** tracker-only updates between rule samples generate zero Line Detector, Line Counting, or Field Detector notifications and leave those rules' state intact

#### Scenario: Select ObjectTracker and both recognition modules

- **WHEN** a live profile selects ObjectTracker, LicensePlateRecognition and FaceRecognition with the configured recognition schedules
- **THEN** each recognition module continues to publish on its existing observation schedule alongside the faster ObjectTracker frames
