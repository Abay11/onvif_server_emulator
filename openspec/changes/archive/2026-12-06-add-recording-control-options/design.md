# Design

## Context

`RecordingArchive::Bind` stores one recording and one job per channel and preserves the initial source profile. The archive stores descriptors and time intervals. Replay generates JPEG video, optional audio, and optional synthetic metadata from those descriptors. The Recording Control handler currently emits four capability flags. Device `GetServices` already reuses service-specific capability builders for Search and Replay.

The contract is [Recording Control 26.06 §§5.20 and 5.25](https://www.onvif.org/specs/2606/ONVIF-RecordingControl-Service-Spec-v2606.pdf) and [Core 26.06 §8.1.2.2](https://www.onvif.org/specs/2606/ONVIF-Core-Spec-v2606.pdf). Use the [26.06 Recording WSDL](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/recording.wsdl), which imports [onvif.xsd](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/onvif.xsd) and its included [common.xsd](https://raw.githubusercontent.com/onvif/specs/26.06/wsdl/ver10/schema/common.xsd). Resolve the imported dependencies with the repository's [pinned ONVIF contract cache](../../../../docs/NVR_PROTOCOL.md).

## Goals / Non-Goals

Keep recording identity and eligibility in the shared archive and media profile model. Publish a common capabilities payload through both SOAP entry points. The existing synthetic archive data model defines the scope of the operation.

## Decisions

### Resolve options from the archived recording

Register `GetRecordingOptions` with `READ_MEDIA`. Its SOAP 1.2 action is `http://www.onvif.org/ver10/recording/wsdl/GetRecordingOptions`. Validate expanded element names for the operation and required `trc:RecordingToken`, accepting both arbitrary prefixes and the default namespace. Follow the namespace-aware Replay capability request pattern and use the shared SOAP fault helpers. Apply the `tt:RecordingReference` limit of 64 XML characters and preserve the token's string value for lookup. Use the same `NoRecording` fault as Recording Configuration when lookup fails. Check the empty `GetServiceCapabilities` request in the same service namespace under `PRE_AUTH` and use the corresponding capability action.

Look up the archive entry by recording token. Use `RecordingProfileAvailable` under the media profile read lock to determine whether the bound source is still selectable. Use an empty `CompatibleSources` value when the bound profile is unavailable. The fixed binding makes the bound token the only eligible profile, even where sibling profiles share the same video source. Serialize the required `trc:Options/trc:Job` and `trc:Options/trc:Track` in order with zero spare counts.

### Build capabilities once from startup state

Build an immutable Recording Control capability payload after the topology and archive are loaded, then reuse it in the direct handler and the enabled Recording Control entry in Device `GetServices`. Count the union of configured channel tokens and distinct channel tokens in the loaded archive. A new job on a configured channel consumes an existing slot and does not change capacity. A retained entry for a removed channel remains discoverable and counts once. Use that capacity for `MaxRecordings` and `MaxRecordingJobs`.

Start the encoding list with `JPEG`. Use the audio configurations that can be assigned to recordable profiles in the startup topology and the usable audio formats retained in the archive. Reuse the canonical ONVIF audio mapping used by Recording Search, so PCMA and PCMU contribute one `G711` entry. Avoid deriving support from attached profiles alone because profile associations can change during the run. Preserve metadata support for the synthetic metadata track and keep the dynamic creation flags false.

### Model recording bitrate capacity

Use a documented synthetic rate budget in kbit/s. Base the video share on the existing maximum JPEG dimensions and frame rate using a 24-bit-per-pixel nominal video budget. Add the maximum supported single audio track bitrate from the startup format options and saved playable descriptors, and reserve 1 kbit/s for the single synthetic metadata track, whose replay emits one small XML payload per second. Publish the rounded-up per-recording budget as `MaxRate`, and the same budget times the slot count as `MaxTotalRate`. Use wide arithmetic for the intermediate values and finite `xs:float`-compatible output.

## Risks / Trade-offs

- Replay generates variable-size frames on demand and the archive stores time intervals. Document the rate fields as modeled simulator capacity. Disk throughput, compression ratios, and transport pacing are outside that model.
- A saved recording can outlive a channel or profile. Keep it addressable by recording token and test the empty compatible-source list.
- Compare the direct and Device capability responses and check recording capacity, rate limits, and the encoding list in the recording smoke test.

## Migration Plan

Deploy by rebuilding and restarting the server. Existing archive and configuration files load in place. Roll back by restoring the previous binary.
