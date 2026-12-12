# Tasks

## 1. Tracker publication and scheduling

- [x] 1.1 Extract shared tracker publication from `AnalyticsRules::SampleObject` and add a scene-only entry point. Extend the scene description and rule tests to verify changing normalized geometry, stable ID, fresh sample UTC, per-configuration settings, and unchanged line, count, and field state between rule samples.
- [x] 1.2 Add the per-source scene timer and waypoint interpolation to the line generator. Use controlled timing in tests to verify the 200 ms target, movement before the first 30-second rule tick, existing automatic/manual rule samples, interval reconfiguration, disabled automatic line notifications, and cancellation at shutdown.
- [x] 1.3 Update `docs/RTSP_METADATA.md` and `docs/architecture.md` with the tracker cadence, detector schedule relationship, and synthetic timing limitation. Check that the documented metadata profile settings and smoke commands match the implementation.

## 2. Live RTSP regression coverage

- [x] 2.1 Extend `unit_tests/scene_metadata_smoke.py` with a cadence check using a source-built server and the standard 30-second Line Detector interval on a disposable config. Observe several fresh frames within a short window and check UTC deltas with scheduling tolerance, stable ObjectId, and movement of both box and center. Use the existing pinned schema option to validate the RTP XML.
- [x] 2.2 Verify configured module and source isolation, recognition schedules, and latest-snapshot recovery with faster tracker output. Retain the mixed RTSP/PullPoint line-event check for matching ObjectId and UtcTime and assert that scene-only ticks produce no extra rule notifications.

## 3. Integration validation

- [x] 3.1 Use the documented metadata-enabled Docker `dev` workflow from WSL. Run CMake with `ENABLE_UNIT_TESTS=ON`, build, and run `ctest --test-dir build --output-on-failure`. Against the source-built server with disposable configs, run `python3 unit_tests/network_smoke.py --profile-uris` and the scene metadata checks with the pinned 24.12 contract cache. Record the commands run and any validation limits.
- [x] 3.2 Enable analytics in both shipped metadata configurations and document the new default. Verify Media and Media2 report the default and a fresh main profile delivers tracker frames over RTSP without a configuration write.
