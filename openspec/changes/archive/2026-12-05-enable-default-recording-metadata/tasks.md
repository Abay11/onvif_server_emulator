# Tasks

## 1. Enable Metadata on the shipped main stream

- [x] 1.1 Associate `ProfileToken0` with `MetadataToken0` in `server_configs/channels.config`. Confirm that Media and Media2 expose the association and that the main live stream advertises Metadata in SDP and continues delivering Video and Audio.
- [x] 1.2 Start with the shipped configuration and no saved archive. Confirm that Recording Control and Search agree on Video, Audio and Metadata track identities, Search reports the 24-hour initial coverage, and Replay advertises and delivers Metadata across the startup boundary.
- [x] 1.3 Open a saved Video and Audio archive with the new profile association. Confirm that the recording and job tokens, track descriptors, and historical intervals are preserved. Update `docs/NVR_CHANNELS.md` with the shipped track set and the steps to create a Metadata-enabled recording on a channel without a saved recording or in a separate configuration directory.

## 2. Verify recording track filters

- [x] 2.1 Use stopped recordings with Video, Video+Metadata, and Video+Audio+Metadata. Confirm that both the Metadata and Video+Metadata predicates return exactly the last two recording tokens. Compare the returned track identities with `GetRecordings` and `GetRecordingInformation`, and compare UTC bounds between the Search responses.
- [x] 2.2 Query an archive with Video and Audio coverage only and confirm that both Metadata predicates return an empty `Completed` page. Confirm that Video, Audio and Video+Audio predicates still select recordings according to their saved tracks.

## 3. Verify scoped archive event searches

- [x] 3.1 Document the token and interval selection procedure in `docs/NVR_CHANNELS.md`. Follow it with a stopped recording and confirm that the token returned by `GetRecordings` resolves in `GetRecordingInformation` and scopes `FindEvents`. Confirm that empty and unknown recording tokens in `GetRecordingInformation` return `ter:InvalidArgVal` and `ter:InvalidToken`.
- [x] 3.2 Use a known completed interval and the topics from `GetEventProperties`. Confirm the transition timestamps and property values for endpoints inside, on and outside the recording boundaries in both search directions. Check virtual events with `IncludeStartState` and the first matching event in each direction with `MaxMatches=1`.
- [x] 3.3 Use an interval with multiple matches and fetch one result per page. Confirm that a fetch before the initial deadline renews the unfinished session, another fetch succeeds beyond the original deadline, and a request after the latest deadline returns `InvalidToken` with matches still pending.
- [x] 3.4 Correct any confirmed Search contract discrepancies from the valid archive requests and verify the corresponding responses and faults against the cited ONVIF definitions.

## 4. Verify service integration

- [x] 4.1 Compare the Search capabilities exposed through Device `GetServices` and Search `GetServiceCapabilities`. Confirm that a limited recording search still returns distinct pages within `MaxMatches` and `MaxResults`, completes on the last page, and rejects subsequent use of the token.
