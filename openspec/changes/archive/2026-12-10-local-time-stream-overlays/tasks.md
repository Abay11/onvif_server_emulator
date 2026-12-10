# Tasks

## 1. Live date and time

- [x] 1.1 Change the live date and time formatter to use the emulator process's local zone. Verify `Date`, `Time`, and `DateAndTime` keep their selected formats with a non-UTC offset and a date rollover.
- [x] 1.2 Add decoded-frame coverage for synthetic and file-backed live profiles and a manual alias. Verify the displayed date and advancing time against the process zone and exercise an edit on an open stream.
- [x] 1.3 Update `docs/MEDIA2_OSD.md` and the live OSD description in `docs/WEB_UI.md`. Check that both explain which process zone applies in WSL and containers and retain the documented date and time formats.

## 2. Archive playback date and time

- [x] 2.1 Bind the pre-encode replay clock to each video branch's committed offset and TIME segment. Verify the archive instant for the first frame and later frames, including a subsecond start and the boundary between two displayed seconds.
- [x] 2.2 Replace the archive timer with the fixed local date and time renderer. Verify decoding yields a readable label and that editing or removing live OSDs leaves it visible on open and new replay sessions.
- [x] 2.3 Extend `unit_tests/recording_storage_smoke.py` using its replay sessions and RTP parsers. Compare complete decoded JPEGs with their own `0xABAC` NTP timestamps for initial PLAY, advancing frames, repeated and backward immediate seeks, a seek into a gap, and a rejected seek. Cover independent sessions, UDP and interleaved TCP, and both pacing modes. Use a non-UTC server zone and archived timestamps that exercise a different calendar date and historical daylight saving offsets.
- [x] 2.4 Update `docs/NVR_CHANNELS.md` and `docs/architecture.md` with the built-in replay display, its local format, the UTC RTP timestamp, and seek behavior. Check the explanation against the decoded-frame and wire checks.

## 3. Integration validation

- [x] 3.1 Build the application and test target in the documented WSL development workflow and run `ctest --test-dir build --output-on-failure`. Record the commands and results.
- [x] 3.2 Run `unit_tests/network_smoke.py`, the Media2 OSD smoke test, and the archive replay smoke test using configuration copies and the documented network and contract settings. Report the observed frame, pacing, and RTP signaling results and any environment limits.
