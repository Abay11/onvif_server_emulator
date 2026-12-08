#include "RecordingArchive.h"
#include "../utility/DateTime.hpp"
#include "../utility/ForwardAudio.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/VideoEncoding.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <algorithm>
#include <filesystem>
#include <limits>
#include <set>
#include <sstream>
#include <tuple>

namespace osrv
{
namespace
{
using Tree = RecordingArchive::Tree;
using Time = RecordingArchive::Time;
using Micros = std::chrono::microseconds;

long long Ticks(Time time)
{
	return std::chrono::duration_cast<Micros>(time.time_since_epoch()).count();
}

Time ReadTime(const Tree& record, const char* field)
{
	const Micros stamp{record.get<long long>(field)};
	if (stamp < std::chrono::ceil<Micros>(Time::min().time_since_epoch()) ||
		stamp > std::chrono::floor<Micros>(Time::max().time_since_epoch()))
		throw std::runtime_error("Recording archive contains an out-of-range timestamp");
	return Time{stamp};
}

std::string Token()
{
	return boost::uuids::to_string(boost::uuids::random_generator()());
}

bool IsOpen(const RecordingArchive::Track& track)
{
	return !track.history.empty() && !track.history.back().end;
}

std::string Encoding(const RecordingArchive::Source& source, std::string_view type)
{
	if (type == "Video")
		return source.video.empty() ? "" : "JPEG";
	if (type == "Audio")
	{
		if (!source.audio)
			return "";
		try
		{
			const auto& format = utility::media::ResolveAudioFormat(*source.audio);
			return format.variant == "AAC" ?
				std::string(format.rtpEncoding) + "/" + std::to_string(format.sampleRate) : std::string(format.rtpEncoding);
		}
		catch (const std::exception&)
		{
			return source.audio->get<std::string>("Encoding", "");
		}
	}
	return source.metadata ? "Metadata" : "";
}

template<typename Nodes>
RecordingArchive::Transfer Aggregate(const Nodes& nodes)
{
	using Transfer = RecordingArchive::Transfer;
	bool active = false;
	bool idle = false;
	for (const auto& node : nodes)
	{
		if (node.state == Transfer::Error)
			return Transfer::Error;
		active |= node.state != Transfer::Idle;
		idle |= node.state != Transfer::Active;
	}
	return active ? (idle ? Transfer::PartiallyActive : Transfer::Active) : Transfer::Idle;
}

RecordingArchive::Source ReadSource(const Tree& node, const std::string& channel)
{
	RecordingArchive::Source source;
	source.channel = channel;
	source.profile = node.get<std::string>("profile");
	source.videoSource = node.get<std::string>("videoSource");
	source.name = node.get<std::string>("name");
	source.address = node.get<std::string>("address");
	source.video = node.get_child("video");
	if (!source.video.empty())
		utility::media::ReadJpegSettings(source.video);
	if (auto audio = node.get_child_optional("audio"))
		source.audio = *audio;
	source.metadata = node.get<bool>("metadata", false);
	source.tag = node.get<std::string>("tag", "");
	return source;
}

Tree WriteSource(const RecordingArchive::Source& source)
{
	Tree node;
	node.put("channel", source.channel);
	node.put("profile", source.profile);
	node.put("videoSource", source.videoSource);
	node.put("name", source.name);
	node.put("address", source.address);
	node.put_child("video", source.video);
	if (source.audio)
		node.put_child("audio", *source.audio);
	node.put("metadata", source.metadata);
	node.put("tag", source.tag);
	return node;
}

RecordingArchive::Template ReadTemplate(const Tree& node)
{
	using Template = RecordingArchive::Template;
	using Seconds = std::chrono::seconds;
	const auto kind = node.get<std::string>("template.kind", "continuous");
	if (kind == "continuous")
		return {};
	if (kind != "randomized")
		throw std::runtime_error("Unknown recording archive template");
	Template result{Template::Kind::Randomized, Seconds{node.get<long long>("template.recordingMin")},
					Seconds{node.get<long long>("template.recordingMax")}, Seconds{node.get<long long>("template.gapMin")},
					Seconds{node.get<long long>("template.gapMax")}};
	result.Validate();
	return result;
}

void WriteTemplate(Tree& node, const RecordingArchive::Template& settings)
{
	const bool randomized = settings.kind == RecordingArchive::Template::Kind::Randomized;
	node.put("template.kind", randomized ? "randomized" : "continuous");
	if (randomized)
	{
		node.put("template.recordingMin", settings.recordingMin.count());
		node.put("template.recordingMax", settings.recordingMax.count());
		node.put("template.gapMin", settings.gapMin.count());
		node.put("template.gapMax", settings.gapMax.count());
	}
}

std::vector<RecordingArchive::ModeChange> ReadModeHistory(const Tree& node)
{
	std::vector<RecordingArchive::ModeChange> history;
	if (const auto values = node.get_child_optional("modeHistory"))
		for (const auto& [_, item] : *values)
			history.push_back({ReadTime(item, "time"), item.get<bool>("active")});
	return history;
}

Tree WriteModeHistory(const std::vector<RecordingArchive::ModeChange>& history)
{
	Tree result;
	for (const auto& change : history)
	{
		Tree item;
		item.put("time", Ticks(change.time));
		item.put("active", change.active);
		result.push_back({"", std::move(item)});
	}
	return result;
}

RecordingArchive::Interval ReadInterval(const Tree& node)
{
	const auto start = ReadTime(node, "start");
	// The last save may have preceded an unclean shutdown. Resume at the next startup boundary.
	return {start, node.get_child_optional("end") ? ReadTime(node, "end") : start};
}

RecordingArchive::Configuration ChannelConfiguration(const RecordingArchive::Source& source)
{
	return {"urn:onvif-emulator:channel:" + source.channel, source.name, {}, "Synthetic channel " + source.name,
			source.address, source.videoSource, "Synthetic recording", {}};
}

Tree WriteConfiguration(const RecordingArchive::Configuration& configuration)
{
	Tree node;
	node.put("sourceId", configuration.sourceId);
	node.put("name", configuration.name);
	node.put("location", configuration.location);
	node.put("description", configuration.description);
	node.put("address", configuration.address);
	node.put("videoSource", configuration.videoSource);
	node.put("content", configuration.content);
	node.put("retention", configuration.retention.count());
	node.put("retentionMonths", configuration.retentionMonths);
	return node;
}

RecordingArchive::Configuration ReadConfiguration(const Tree& node)
{
	return {node.get<std::string>("sourceId"), node.get<std::string>("name"), node.get<std::string>("location"),
			node.get<std::string>("description"), node.get<std::string>("address"), node.get<std::string>("videoSource"),
			node.get<std::string>("content"), Micros{node.get<Micros::rep>("retention")},
			node.get<unsigned>("retentionMonths", 0)};
}

std::chrono::seconds Draw(std::chrono::seconds minimum, std::chrono::seconds maximum, std::mt19937_64& random)
{
	return std::chrono::seconds{std::uniform_int_distribution<long long>{minimum.count(), maximum.count()}(random)};
}
} // namespace

std::string RecordingUtc(Time time)
{
	return utility::datetime::posix_datetime_to_utc(boost::posix_time::ptime(boost::gregorian::date(1970, 1, 1)) +
																									boost::posix_time::microseconds(Ticks(time)));
}

std::vector<std::string> RecordingTracks(const RecordingArchive::Source& source)
{
	std::vector<std::string> tracks{"Video"};
	if (source.audio)
		tracks.emplace_back("Audio");
	if (source.metadata)
		tracks.emplace_back("Metadata");
	return tracks;
}

bool RecordingArchive::CanSupply(const Source& source, const Track& track)
{
	const auto encoding = Encoding(source, track.type);
	return !encoding.empty() && (track.encoding.empty() || track.encoding == encoding);
}

Tree RecordingSourceXml(const RecordingArchive::Source& source)
{
	return RecordingSourceXml(ChannelConfiguration(source));
}

Tree RecordingSourceXml(const RecordingArchive::Configuration& source)
{
	Tree result;
	result.put("tt:SourceId", source.sourceId);
	result.put("tt:Name", source.name);
	result.put("tt:Location", source.location);
	result.put("tt:Description", source.description);
	result.put("tt:Address", source.address);
	if (!source.videoSource.empty())
		result.put("tt:VideoSourceToken", source.videoSource);
	return result;
}

const char* RecordingTransferName(RecordingArchive::Transfer state)
{
	using Transfer = RecordingArchive::Transfer;
	switch (state)
	{
	case Transfer::Active: return "Active";
	case Transfer::PartiallyActive: return "PartiallyActive";
	case Transfer::Error: return "Error";
	case Transfer::Idle: return "Idle";
	}
	return "Idle";
}

RecordingArchive::RecordingArchive(std::string path, Clock clock, std::mt19937_64 random,
								   SteadyClock monotonic, PhaseError phaseError, std::size_t standaloneCapacity)
	: path_(std::move(path)), clock_(std::move(clock)), monotonic_(std::move(monotonic)),
	  phaseError_(std::move(phaseError)), standaloneCapacity_(standaloneCapacity), random_(std::move(random))
{
	if (!HasSavedArchive())
		return;
	state_.running = false;
	Tree document;
	boost::property_tree::read_json(path_, document);
	const auto version = document.get<int>("version", 0);
	if (version == 0)
		LoadLegacy(document);
	else if (version == 1)
		Load(document);
	else
		throw std::runtime_error("Unsupported recording archive version");
}

void RecordingArchive::LoadLegacy(const Tree& document)
{
	std::set<std::string> channels;
	for (const auto& [channel, node] : document.get_child("recordings"))
	{
		RecordingRecord recording;
		recording.token = node.get<std::string>("token");
		recording.source = std::make_shared<const Source>(ReadSource(node.get_child("source"), channel));
		if (recording.source->video.empty())
			throw std::runtime_error("Legacy recording has no video configuration");
		recording.recordingTemplate = ReadTemplate(node);
		recording.configuration = ChannelConfiguration(*recording.source);
		const auto jobToken = node.get<std::string>("job");
		if (recording.token.empty() || jobToken.empty() || !channels.insert(channel).second ||
			state_.recordings.contains(recording.token) || state_.jobs.contains(jobToken))
			throw std::runtime_error("Recording archive contains invalid or duplicate identities");
		for (const auto& type : RecordingTracks(*recording.source))
		{
			Track track{type, type, "Synthetic " + type, {}};
			for (const auto& [_, interval] : node.get_child("intervals"))
				track.history.push_back({ReadInterval(interval), recording.source, jobToken});
			if (!track.history.empty())
				track.encoding = Encoding(*recording.source, type);
			recording.tracks.emplace(type, std::move(track));
		}
		AttachChannelJob(state_, recording, jobToken);
		auto& job = state_.jobs.at(jobToken);
		job.active = node.get<bool>("active");
		job.modeHistory = ReadModeHistory(node);
		state_.recordings.emplace(recording.token, std::move(recording));
	}
}

void RecordingArchive::Load(const Tree& document)
{
	std::set<std::string> channels;
	for (const auto& [_, node] : document.get_child("recordings"))
	{
		RecordingRecord recording;
		recording.token = node.get<std::string>("token");
		recording.channelJob = node.get<std::string>("channelJob");
		std::vector<std::shared_ptr<const Source>> sources;
		for (const auto& [_, source] : node.get_child("sources"))
			sources.push_back(std::make_shared<const Source>(ReadSource(source, source.get<std::string>("channel"))));
		recording.source = sources.at(node.get<std::size_t>("source"));
		recording.recordingTemplate = ReadTemplate(node);
		recording.configuration = ReadConfiguration(node.get_child("configuration"));
		for (const auto& [_, value] : node.get_child("tracks"))
		{
			Track track{value.get<std::string>("token"), value.get<std::string>("type"),
						value.get<std::string>("description"), {}};
			track.encoding = value.get<std::string>("encoding", "");
			for (const auto& [_, interval] : value.get_child("history"))
			{
				track.history.push_back({ReadInterval(interval), sources.at(interval.get<std::size_t>("source")),
										interval.get<std::string>("job")});
			}
			if (track.token.empty() || !recording.tracks.emplace(track.token, std::move(track)).second)
				throw std::runtime_error("Invalid track identity in recording archive");
		}
		if ((!recording.source->channel.empty() && !channels.insert(recording.source->channel).second) ||
			recording.token.empty() || !state_.recordings.emplace(recording.token, std::move(recording)).second)
			throw std::runtime_error("Invalid recording identity in recording archive");
	}
	for (const auto& [_, value] : document.get_child("receivers"))
	{
		ReceiverRecord receiver{value.get<std::string>("token"),
			{value.get<std::string>("mode"), value.get<std::string>("uri"), value.get<std::string>("transport")},
			value.get<bool>("automatic"), 1};
		if (receiver.token.empty() || !state_.receivers.emplace(receiver.token, std::move(receiver)).second)
			throw std::runtime_error("Invalid receiver identity in recording archive");
	}
	for (const auto& [_, value] : document.get_child("jobs"))
	{
		JobRecord job;
		job.token = value.get<std::string>("token");
		job.recording = value.get<std::string>("recording");
		job.active = value.get<bool>("active");
		job.priority = value.get<unsigned>("priority");
		job.activation = value.get<std::uint64_t>("activation", 0);
		state_.activation = std::max(state_.activation, job.activation);
		job.modeHistory = ReadModeHistory(value);
		const auto recording = state_.recordings.find(job.recording);
		if (recording == state_.recordings.end())
			throw std::runtime_error("Recording job references an unknown recording");
		for (const auto& [_, node] : value.get_child("sources"))
		{
			JobSource source;
			source.token = node.get<std::string>("token");
			source.implicit = node.get<bool>("implicit", false);
			const auto type = node.get<std::string>("kind");
			if (type == "receiver" && state_.receivers.contains(source.token))
				source.kind = JobSource::Kind::Receiver;
			else if (type != "profile" || source.token.empty())
				throw std::runtime_error("Invalid recording job source");
			for (const auto& [_, mapping] : node.get_child("tracks"))
			{
				auto destination = mapping.get<std::string>("destination");
				if (!recording->second.tracks.contains(destination))
					throw std::runtime_error("Recording job references an unknown track");
				source.tracks.push_back({mapping.get<std::string>("sourceTag"), std::move(destination)});
			}
			job.sources.push_back(std::move(source));
		}
		if (job.token.empty() || !state_.jobs.emplace(job.token, std::move(job)).second)
			throw std::runtime_error("Invalid job identity in recording archive");
	}
	for (const auto& [token, recording] : state_.recordings)
		if (!recording.channelJob.empty() && (!state_.jobs.contains(recording.channelJob) ||
			state_.jobs.at(recording.channelJob).recording != token))
			throw std::runtime_error("Invalid channel job association in recording archive");
}

void RecordingArchive::Template::Validate() const
{
	using namespace std::chrono;
	if (kind == Kind::Randomized &&
		(recordingMin < seconds{1} || recordingMax < recordingMin ||
		 gapMin < seconds{1} || gapMax < gapMin ||
		 std::max(recordingMax, gapMax) > duration_cast<seconds>(Time::duration::max())))
		throw std::invalid_argument("Randomized template requires positive and ordered recording and gap bounds");
}

RecordingArchive::View RecordingArchive::Read()
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	View result{std::chrono::time_point_cast<Micros>(clock_()), {}};
	result.entries.reserve(state_.recordings.size());
	for (const auto& [_, recording] : state_.recordings)
		result.entries.push_back(Project(state_, recording, ChannelJob(recording)));
	std::ranges::sort(result.entries, {}, [](const Entry& entry) {
		return std::tie(entry.source.channel, entry.token);
	});
	return result;
}

std::vector<RecordingArchive::Entry> RecordingArchive::Snapshot()
{
	return Read().entries;
}

namespace
{
std::vector<RecordingArchive::Span> MergeSpans(std::vector<RecordingArchive::Span> spans)
{
	using Span = RecordingArchive::Span;
	std::ranges::sort(spans, {}, &Span::start);
	std::vector<Span> coverage;
	for (const auto& span : spans)
	{
		if (coverage.empty() || coverage.back().end < span.start)
			coverage.push_back(span);
		else if (span.end >= coverage.back().end)
		{
			auto& previous = coverage.back();
			previous.open = span.open || (span.end == previous.end && previous.open);
			previous.end = span.end;
		}
	}
	return coverage;
}
} // namespace

std::optional<RecordingArchive::Span> RecordingArchive::View::AvailableSpan(
	const Entry& entry, const Interval& interval) const
{
	auto end = interval.end.value_or(now);
	if (!interval.end)
	{
		if (entry.phase)
			end = std::min(end, entry.phase->end);
		// Publish only complete one-second chunks measured from the interval start.
		const auto elapsed = Micros{Ticks(end) - Ticks(interval.start)};
		end -= elapsed % std::chrono::seconds{1};
	}
	if (end <= interval.start)
		return std::nullopt;
	return Span{interval.start, end, !interval.end && (!entry.phase || now < entry.phase->end)};
}

std::vector<RecordingArchive::Span> RecordingArchive::View::Coverage(const Entry& entry) const
{
	std::vector<Span> spans;
	for (const auto& [_, track] : entry.tracks)
		for (const auto& interval : track.history)
			if (auto span = AvailableSpan(entry, interval))
				spans.push_back(*span);
	return MergeSpans(std::move(spans));
}

std::vector<RecordingArchive::Span> RecordingArchive::View::Coverage(const Entry& entry, const Track& track) const
{
	std::vector<Span> spans;
	for (const auto& interval : track.history)
		if (auto span = AvailableSpan(entry, interval))
			spans.push_back(*span);
	return MergeSpans(std::move(spans));
}

const RecordingArchive::JobRecord* RecordingArchive::ChannelJob(const RecordingRecord& recording) const
{
	const auto job = state_.jobs.find(recording.channelJob);
	return job == state_.jobs.end() ? nullptr : &job->second;
}

RecordingArchive::Entry RecordingArchive::Project(const State& state, const RecordingRecord& recording,
												 const JobRecord* job)
{
	Entry entry;
	entry.token = recording.token;
	entry.source = *recording.source;
	entry.recordingTemplate = recording.recordingTemplate;
	entry.phase = recording.phase;
	entry.tracks = recording.tracks;
	entry.configuration = recording.configuration;
	if (job)
	{
		entry.jobToken = job->token;
		entry.active = job->active;
		entry.modeHistory = job->modeHistory;
		entry.channelState = JobStatus(state, *job).state;
	}
	for (const auto& [_, current] : state.jobs)
		if (current.recording == recording.token)
		{
			entry.recordingActive |= current.active;
			entry.sources.insert(entry.sources.end(), current.sources.begin(), current.sources.end());
		}
	const auto video = std::ranges::find_if(recording.tracks, [](const auto& pair) { return pair.second.type == "Video"; });
	const auto track = video != recording.tracks.end() ? video : recording.tracks.begin();
	if (track != recording.tracks.end())
		entry.intervals.assign(track->second.history.begin(), track->second.history.end());
	return entry;
}

std::optional<RecordingArchive::Entry> RecordingArchive::Recording(std::string_view token)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	const auto found = state_.recordings.find(token);
	if (found == state_.recordings.end())
		return std::nullopt;
	return Project(state_, found->second, ChannelJob(found->second));
}

std::optional<RecordingArchive::Entry> RecordingArchive::Job(std::string_view token)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	const auto found = state_.jobs.find(token);
	if (found == state_.jobs.end())
		return std::nullopt;
	return Project(state_, state_.recordings.at(found->second.recording), &found->second);
}

RecordingArchive::RecordingRecord& RecordingArchive::RequireRecording(State& state, std::string_view token)
{
	const auto item = state.recordings.find(token);
	if (item == state.recordings.end())
		throw Fault(Error::NoRecording, "Recording does not exist");
	return item->second;
}

RecordingArchive::Track& RecordingArchive::RequireTrack(RecordingRecord& recording, std::string_view token)
{
	const auto item = recording.tracks.find(token);
	if (item == recording.tracks.end())
		throw Fault(Error::NoTrack, "Track does not exist in this recording");
	return item->second;
}

std::string RecordingArchive::CreateRecording(Configuration configuration)
{
	std::lock_guard lock(mutex_);
	const auto count = std::ranges::count_if(state_.recordings, [](const auto& pair) {
		return pair.second.source->channel.empty();
	});
	if (static_cast<std::size_t>(count) >= standaloneCapacity_)
		throw Fault(Error::MaxRecordings, "All standalone recording slots are in use");
	RecordingRecord recording;
	recording.token = Token();
	recording.source = std::make_shared<const Source>();
	configuration.retention = Micros::zero();
	configuration.retentionMonths = 0;
	recording.configuration = std::move(configuration);
	for (const auto& [token, type] : {std::pair{"VIDEO001", "Video"}, {"AUDIO001", "Audio"}, {"META001", "Metadata"}})
		recording.tracks.emplace(token, Track{token, type, {}, {}});
	const auto token = recording.token;
	auto candidate = state_;
	candidate.recordings.emplace(token, std::move(recording));
	Save(std::move(candidate));
	return token;
}

void RecordingArchive::SetRecordingConfiguration(std::string_view token, Configuration configuration)
{
	std::lock_guard lock(mutex_);
	if (configuration.retention < Micros::zero())
		throw Fault(Error::BadConfiguration, "Maximum retention time cannot be negative");
	auto candidate = state_;
	auto& recording = RequireRecording(candidate, token);
	recording.configuration = std::move(configuration);
	Prune(recording, std::chrono::time_point_cast<Micros>(clock_()));
	Save(std::move(candidate));
}

void RecordingArchive::ReleaseReceivers(State& state)
{
	std::set<std::string_view> referenced;
	for (const auto& [_, job] : state.jobs)
		for (const auto& source : job.sources)
			if (source.kind == JobSource::Kind::Receiver)
				referenced.insert(source.token);
	std::erase_if(state.receivers, [&](const auto& pair) {
		return pair.second.automatic && !referenced.contains(pair.first);
	});
}

void RecordingArchive::DeleteRecording(std::string_view token)
{
	std::lock_guard lock(mutex_);
	auto candidate = state_;
	const auto& recording = RequireRecording(candidate, token);
	candidate.recordings.erase(recording.token);
	std::erase_if(candidate.jobs, [token](const auto& pair) { return pair.second.recording == token; });
	ReleaseReceivers(candidate);
	Save(std::move(candidate));
}

std::string RecordingArchive::CreateTrack(std::string_view token, const std::string& type, std::string description)
{
	std::lock_guard lock(mutex_);
	auto candidate = state_;
	auto& recording = RequireRecording(candidate, token);
	if (type != "Video" && type != "Audio" && type != "Metadata")
		throw Fault(Error::BadConfiguration, "Invalid track type");
	if (std::ranges::any_of(recording.tracks, [&](const auto& pair) { return pair.second.type == type; }))
		throw Fault(Error::MaxTracks, "A track of this type already exists");
	auto track = Token();
	recording.tracks.emplace(track, Track{track, type, std::move(description), {}});
	Save(std::move(candidate));
	return track;
}

void RecordingArchive::SetTrackDescription(std::string_view token, std::string_view track, std::string description)
{
	std::lock_guard lock(mutex_);
	auto candidate = state_;
	auto& recording = RequireRecording(candidate, token);
	RequireTrack(recording, track).description = std::move(description);
	Save(std::move(candidate));
}

void RecordingArchive::DeleteTrack(std::string_view token, std::string_view track)
{
	std::lock_guard lock(mutex_);
	auto candidate = state_;
	auto& recording = RequireRecording(candidate, token);
	const auto& removed = RequireTrack(recording, track);
	for (auto& [_, job] : candidate.jobs)
		if (job.recording == token)
			for (auto& source : job.sources)
				std::erase_if(source.tracks, [track](const auto& mapping) { return mapping.destination == track; });
	recording.tracks.erase(removed.token);
	Save(std::move(candidate));
}

RecordingArchive::JobRecord& RecordingArchive::RequireJob(State& state, std::string_view token)
{
	const auto item = state.jobs.find(token);
	if (item == state.jobs.end())
		throw Fault(Error::NoJob, "Recording job does not exist");
	return item->second;
}

std::size_t RecordingArchive::CountJobs(const State& state, std::string_view recording)
{
	return std::ranges::count_if(state.jobs, [&](const auto& pair) { return pair.second.recording == recording; });
}

std::shared_ptr<const RecordingArchive::Source> RecordingArchive::FindSource(const State& state,
	const JobSource& source, std::string_view type, std::string_view tag)
{
	if (source.kind == JobSource::Kind::Receiver)
	{
		const auto receiver = state.receivers.find(source.token);
		if (receiver == state.receivers.end())
			return nullptr;
		const auto& streams = receiver->second.streams;
		const auto kind = [&](const auto& stream) { return type.empty() || !Encoding(*stream, type).empty(); };
		const auto stream = std::ranges::find_if(streams, [&](const auto& input) {
			return kind(input) && (tag.empty() || tag == input->tag);
		});
		if (stream != streams.end())
			return *stream;
		if (tag == type && std::ranges::count_if(streams, kind) == 1)
			return *std::ranges::find_if(streams, kind);
		return nullptr;
	}
	const auto profile = state.profiles.find(source.token);
	return profile == state.profiles.end() ? nullptr : profile->second;
}

void RecordingArchive::ValidateJob(State& state, JobRecord& job, const std::optional<std::string>& defaultReceiverUri)
{
	const auto& recording = RequireRecording(state, job.recording);
	if (job.sources.empty() || job.priority > static_cast<unsigned>(std::numeric_limits<int>::max()))
		throw Fault(Error::BadConfiguration, "A recording job requires valid priority and sources");
	std::set<std::string> destinations;
	for (auto& source : job.sources)
	{
		if (source.autoCreate && source.token.empty())
		{
			if (!defaultReceiverUri)
				throw Fault(Error::BadConfiguration, "Receiver support is disabled");
			if (state.receivers.size() >= ReceiverCapacity)
				throw Fault(Error::MaxReceivers, "All Receiver slots are in use");
			source.kind = JobSource::Kind::Receiver;
			source.token = Token();
			state.receivers.emplace(source.token,
				ReceiverRecord{source.token, {"AutoConnect", *defaultReceiverUri, "RTSP"}, true, 1});
		}
		source.autoCreate = false;
		if (source.kind == JobSource::Kind::Receiver)
		{
			if (!defaultReceiverUri || !state.receivers.contains(source.token))
				throw Fault(Error::BadConfiguration, "Unknown or disabled Receiver source");
			source.implicit = source.tracks.empty();
		}
		else if (!FindSource(state, source))
			throw Fault(Error::BadConfiguration, "Unknown or unavailable Media Profile source");

		if (source.tracks.empty())
			for (const auto& [_, track] : recording.tracks)
				if (const auto media = FindSource(state, source, track.type);
					media && !destinations.contains(track.token) && !Encoding(*media, track.type).empty())
					source.tracks.push_back({media->tag.empty() ? track.type : media->tag, track.token});

		for (const auto& mapping : source.tracks)
		{
			const auto track = recording.tracks.find(mapping.destination);
			if (track == recording.tracks.end() || !destinations.insert(mapping.destination).second ||
				(source.kind == JobSource::Kind::Profile &&
				 Encoding(*FindSource(state, source), track->second.type).empty()))
				throw Fault(Error::BadConfiguration, "Invalid source-to-track mapping");
		}
	}
}

bool RecordingArchive::AssignReceiverTracks(State& state, std::string_view receiver)
{
	bool changed = false;
	for (auto& [_, job] : state.jobs)
	{
		const auto& recording = state.recordings.at(job.recording);
		for (auto& source : job.sources)
			if (source.kind == JobSource::Kind::Receiver && source.token == receiver && source.implicit)
				for (const auto& [token, track] : recording.tracks)
				{
					const auto media = FindSource(state, source, track.type);
					if (!media)
						continue;
					const auto tag = media->tag.empty() ? track.type : media->tag;
					const auto existing = std::ranges::find(source.tracks, token, &Mapping::destination);
					if (existing != source.tracks.end())
					{
						if (existing->sourceTag != tag &&
							!FindSource(state, source, track.type, existing->sourceTag))
						{
							existing->sourceTag = tag;
							changed = true;
						}
						continue;
					}
					const auto used = std::ranges::any_of(job.sources, [&](const auto& input) {
						return std::ranges::any_of(input.tracks, [&](const auto& mapping) {
							return mapping.destination == token;
						});
					});
					if (!used)
					{
						source.tracks.push_back({tag, token});
						changed = true;
					}
				}
	}
	return changed;
}

const RecordingArchive::JobRecord* RecordingArchive::Winner(const State& state, std::string_view recording,
														   std::string_view track)
{
	const JobRecord* winner = nullptr;
	for (const auto& [_, job] : state.jobs)
		if (job.active && job.recording == recording &&
			(!winner || std::tie(winner->priority, winner->activation, winner->token) <
						std::tie(job.priority, job.activation, job.token)))
			for (const auto& source : job.sources)
				if (std::ranges::any_of(source.tracks, [&](const auto& mapping) { return mapping.destination == track; }))
				{
					winner = &job;
					break;
				}
	return winner;
}

RecordingArchive::JobState RecordingArchive::JobStatus(const State& state, const JobRecord& job)
{
	JobState result{Transfer::Idle, {}};
	const auto& recording = state.recordings.at(job.recording);
	const bool window = state.running && (!recording.phase || recording.phase->recording);
	for (const auto& source : job.sources)
	{
		SourceState status{source, Transfer::Idle, {}};
		for (const auto& mapping : source.tracks)
		{
			TrackState trackStatus{mapping, Transfer::Idle, {}};
			if (window && Winner(state, job.recording, mapping.destination) == &job)
			{
				const auto& track = recording.tracks.at(mapping.destination);
				const auto media = FindSource(state, source, track.type, mapping.sourceTag);
				const auto encoding = media ? Encoding(*media, track.type) : "";
				if (encoding.empty() || (!track.encoding.empty() && track.encoding != encoding))
				{
					trackStatus.state = Transfer::Error;
					trackStatus.error = encoding.empty() ? "Source unavailable" : "Incompatible Stream";
				}
				else
					trackStatus.state = Transfer::Active;
			}
			status.tracks.push_back(std::move(trackStatus));
		}
		status.state = Aggregate(status.tracks);
		if (status.tracks.empty() && source.implicit && job.active && window)
			status.state = Transfer::Error;
		result.sources.push_back(std::move(status));
	}
	result.state = Aggregate(result.sources);
	return result;
}

bool RecordingArchive::UpdateTransfers(State& state, RecordingRecord& recording, Time now)
{
	bool changed = false;
	for (auto& [token, track] : recording.tracks)
	{
		const auto winner = Winner(state, recording.token, token);
		std::shared_ptr<const Source> media;
		std::string encoding;
		if (winner && state.running && (!recording.phase || recording.phase->recording))
			for (const auto& source : winner->sources)
				if (const auto mapping = std::ranges::find(source.tracks, token, &Mapping::destination);
					mapping != source.tracks.end())
				{
					media = FindSource(state, source, track.type, mapping->sourceTag);
					encoding = media ? Encoding(*media, track.type) : "";
					if (encoding.empty() || (!track.encoding.empty() && track.encoding != encoding))
						media.reset();
					break;
				}
		if (IsOpen(track))
		{
			auto& interval = track.history.back();
			if (media && interval.job == winner->token && interval.source == media)
				continue;
			interval.end = std::max(interval.start, now);
			changed = true;
		}
		if (media)
		{
			track.encoding = std::move(encoding);
			track.history.push_back({{now, {}}, std::move(media), winner->token});
			changed = true;
		}
	}
	return changed;
}

void RecordingArchive::SetProfiles(std::vector<Source> sources)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = state_;
	candidate.profiles.clear();
	for (auto& source : sources)
	{
		const auto previous = state_.profiles.find(source.profile);
		const auto token = source.profile;
		candidate.profiles.emplace(token, previous != state_.profiles.end() && *previous->second == source ?
			previous->second : std::make_shared<const Source>(std::move(source)));
	}
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	bool changed = false;
	for (auto& [_, recording] : candidate.recordings)
		changed |= UpdateTransfers(candidate, recording, now);
	if (changed)
		Save(std::move(candidate));
	else
		state_.profiles = std::move(candidate.profiles);
}

RecordingArchive::JobRecord RecordingArchive::CreateJob(JobRecord job,
													   const std::optional<std::string>& defaultReceiverUri)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = state_;
	auto& recording = RequireRecording(candidate, job.recording);
	if (CountJobs(candidate, job.recording) >= JobsPerRecording)
		throw Fault(Error::MaxJobs, "All job slots for this recording are in use");
	ValidateJob(candidate, job, defaultReceiverUri);
	job.token = Token();
	job.modeHistory.clear();
	job.activation = 0;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	ChangeMode(candidate, job, job.active, now);
	candidate.jobs.emplace(job.token, job);
	auto random = random_;
	Open(candidate, recording, now, steady, random);
	Save(std::move(candidate));
	random_ = random;
	return job;
}

RecordingArchive::JobRecord RecordingArchive::SetJobConfiguration(std::string_view token, JobRecord job,
																 const std::optional<std::string>& defaultReceiverUri)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = state_;
	auto& current = RequireJob(candidate, token);
	if (current.recording != job.recording)
		throw Fault(Error::BadConfiguration, "The target recording cannot be changed");
	ValidateJob(candidate, job, defaultReceiverUri);
	job.token = current.token;
	job.activation = current.activation;
	job.modeHistory = current.modeHistory;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	if (job.active != current.active)
		ChangeMode(candidate, job, job.active, now);
	current = job;
	ReleaseReceivers(candidate);
	auto random = random_;
	Open(candidate, candidate.recordings.at(job.recording), now, steady, random);
	Save(std::move(candidate));
	random_ = random;
	return job;
}

void RecordingArchive::DeleteJob(std::string_view token)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = state_;
	const auto& job = RequireJob(candidate, token);
	auto& recording = candidate.recordings.at(job.recording);
	if (recording.channelJob == token)
		recording.channelJob.clear();
	candidate.jobs.erase(job.token);
	ReleaseReceivers(candidate);
	auto random = random_;
	Open(candidate, recording, std::chrono::time_point_cast<Micros>(clock_()), steady, random);
	Save(std::move(candidate));
	random_ = random;
}

std::vector<RecordingArchive::JobRecord> RecordingArchive::Jobs()
{
	std::lock_guard lock(mutex_);
	std::vector<JobRecord> jobs;
	for (const auto& [_, job] : state_.jobs)
		jobs.push_back(job);
	return jobs;
}

RecordingArchive::JobRecord RecordingArchive::GetJob(std::string_view token)
{
	std::lock_guard lock(mutex_);
	return RequireJob(state_, token);
}

RecordingArchive::JobState RecordingArchive::GetJobState(std::string_view token)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	return JobStatus(state_, RequireJob(state_, token));
}

std::size_t RecordingArchive::SpareJobs(std::string_view token)
{
	std::lock_guard lock(mutex_);
	RequireRecording(state_, token);
	return JobsPerRecording - CountJobs(state_, token);
}

RecordingArchive::ReceiverRecord& RecordingArchive::RequireReceiver(State& state, std::string_view token)
{
	const auto item = state.receivers.find(token);
	if (item == state.receivers.end())
		throw Fault(Error::NoReceiver, "Receiver does not exist");
	return item->second;
}

std::vector<RecordingArchive::ReceiverRecord> RecordingArchive::Receivers()
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	std::vector<ReceiverRecord> receivers;
	for (const auto& [token, receiver] : state_.receivers)
	{
		auto& result = receivers.emplace_back(receiver);
		for (const auto& [_, job] : state_.jobs)
		{
			const auto& recording = state_.recordings.at(job.recording);
			if (!state_.running || (recording.phase && !recording.phase->recording))
				continue;
			for (const auto& source : job.sources)
				if (source.kind == JobSource::Kind::Receiver && source.token == token &&
					((source.implicit && source.tracks.empty() && job.active) ||
					std::ranges::any_of(source.tracks, [&](const auto& mapping) {
						return Winner(state_, job.recording, mapping.destination) == &job;
					})))
					result.demanded = true;
		}
	}
	return receivers;
}

RecordingArchive::ReceiverRecord RecordingArchive::GetReceiver(std::string_view token)
{
	std::lock_guard lock(mutex_);
	return RequireReceiver(state_, token);
}

RecordingArchive::ReceiverRecord RecordingArchive::CreateReceiver(ReceiverRecord::Configuration configuration)
{
	std::lock_guard lock(mutex_);
	if (state_.receivers.size() >= ReceiverCapacity)
		throw Fault(Error::MaxReceivers, "All Receiver slots are in use");
	auto candidate = state_;
	ReceiverRecord receiver{Token(), std::move(configuration), false, 1};
	candidate.receivers.emplace(receiver.token, receiver);
	Save(std::move(candidate));
	return receiver;
}

void RecordingArchive::ChangeReceiver(State& state, ReceiverRecord& receiver,
									  ReceiverRecord::Configuration configuration, Time now)
{
	receiver.configuration = std::move(configuration);
	++receiver.revision;
	receiver.streams.clear();
	receiver.state = "NotConnected";
	for (auto& [_, recording] : state.recordings)
		UpdateTransfers(state, recording, now);
}

void RecordingArchive::ConfigureReceiver(std::string_view token, ReceiverRecord::Configuration configuration)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	auto candidate = state_;
	ChangeReceiver(candidate, RequireReceiver(candidate, token), std::move(configuration),
				   std::chrono::time_point_cast<Micros>(clock_()));
	Save(std::move(candidate));
}

void RecordingArchive::SetReceiverMode(std::string_view token, std::string mode)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	auto candidate = state_;
	auto& receiver = RequireReceiver(candidate, token);
	if (receiver.configuration.mode == mode)
		return;
	auto configuration = receiver.configuration;
	configuration.mode = std::move(mode);
	ChangeReceiver(candidate, receiver, std::move(configuration), std::chrono::time_point_cast<Micros>(clock_()));
	Save(std::move(candidate));
}

void RecordingArchive::DeleteReceiver(std::string_view token)
{
	std::lock_guard lock(mutex_);
	auto candidate = state_;
	const auto& receiver = RequireReceiver(candidate, token);
	for (const auto& [_, job] : candidate.jobs)
		for (const auto& source : job.sources)
			if (source.kind == JobSource::Kind::Receiver && source.token == token)
				throw Fault(Error::ReceiverInUse, "Receiver is referenced by a recording job");
	candidate.receivers.erase(receiver.token);
	Save(std::move(candidate));
}

bool RecordingArchive::SetReceiverMedia(std::string_view token, std::uint64_t revision, std::optional<Source> media,
										std::string connectionState)
{
	if (connectionState.empty())
		connectionState = media ? "Connected" : "NotConnected";
	std::vector<Source> streams;
	if (media)
		streams.push_back(std::move(*media));
	return SetReceiverStreams(token, revision, std::move(streams), std::move(connectionState));
}

bool RecordingArchive::SetReceiverStreams(std::string_view token, std::uint64_t revision, std::vector<Source> streams,
										  std::string connectionState, bool failed)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	const auto item = state_.receivers.find(token);
	if (item == state_.receivers.end() || item->second.revision != revision)
		return false;
	if (!failed && connectionState == item->second.state &&
		std::ranges::equal(streams, item->second.streams, std::equal_to<>{}, std::identity{},
						  [](const auto& stream) -> const Source& { return *stream; }))
		return true;
	auto candidate = state_;
	auto& receiver = RequireReceiver(candidate, token);
	receiver.streams.clear();
	for (auto& stream : streams)
	{
		const auto previous = std::ranges::find_if(item->second.streams, [&](const auto& value) {
			return *value == stream;
		});
		receiver.streams.push_back(previous == item->second.streams.end() ?
			std::make_shared<const Source>(std::move(stream)) : *previous);
	}
	receiver.state = std::move(connectionState);
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	bool changed = AssignReceiverTracks(candidate, token);
	for (auto& [_, recording] : candidate.recordings)
		changed |= UpdateTransfers(candidate, recording, now);
	if (changed)
		Save(std::move(candidate), failed ? token : std::string_view{});
	else
	{
		std::vector<Change> events;
		if (observer_ && item->second.state != receiver.state)
			events.push_back({.kind = Change::Kind::ReceiverState, .time = now, .identity = receiver.token,
				.receiver = receiver});
		if (observer_ && failed)
			events.push_back({.kind = Change::Kind::ReceiverFailure, .time = now, .identity = receiver.token,
				.receiver = receiver});
		item->second.streams = std::move(receiver.streams);
		item->second.state = std::move(receiver.state);
		Publish(std::move(events));
	}
	return true;
}

bool RecordingArchive::Prune(RecordingRecord& recording, Time now)
{
	const auto retention = recording.configuration.retention;
	auto nowTicks = Ticks(now);
	const auto firstTick = std::chrono::ceil<Micros>(Time::min().time_since_epoch()).count();
	const auto months = recording.configuration.retentionMonths;
	if (months)
	{
		using namespace std::chrono;
		// Calendar components use UTC and clip to the last day of the destination month.
		if (months > 12000)
			return false;
		const auto day = floor<days>(now);
		const year_month_day date{day};
		const auto month = date.year() / date.month() - std::chrono::months{months};
		const auto target = month / std::min(date.day(), (month / last).day());
		nowTicks -= duration_cast<Micros>(day - sys_days{target}).count();
	}
	if ((!months && retention == Micros::zero()) || retention.count() >= nowTicks - firstTick)
		return false;
	const Time cutoff{Micros{nowTicks - retention.count()}};
	bool changed = false;
	for (auto& [_, track] : recording.tracks)
	{
		changed |= std::erase_if(track.history, [&](const auto& interval) {
			return interval.end && *interval.end <= cutoff;
		}) != 0;
		for (auto& interval : track.history)
			if (interval.start < cutoff)
			{
				interval.start = cutoff;
				changed = true;
			}
	}
	return changed;
}

void RecordingArchive::Schedule(RecordingRecord& recording, Time now, Steady::time_point steady,
								bool window, std::chrono::seconds minimum, std::chrono::seconds maximum,
								std::mt19937_64& random)
{
	const auto duration = Draw(minimum, maximum, random);
	const auto limit = std::chrono::duration_cast<Steady::duration>(duration);
	const auto utcLimit = std::chrono::duration_cast<Time::duration>(duration);
	if (now > Time::max() - utcLimit || steady > Steady::time_point::max() - limit)
		throw std::invalid_argument("The recording phase exceeds the supported timestamp range");
	recording.phase = Phase{now + utcLimit, steady + limit, window};
}

void RecordingArchive::Open(State& state, RecordingRecord& recording, Time now, Steady::time_point steady,
							std::mt19937_64& random)
{
	const auto active = std::ranges::any_of(state.jobs, [&](const auto& pair) {
		return pair.second.recording == recording.token && pair.second.active;
	});
	if (!active)
		recording.phase.reset();
	const auto& settings = recording.recordingTemplate;
	if (active && state.running && !recording.phase && settings.kind == Template::Kind::Randomized)
		Schedule(recording, now, steady, true, settings.recordingMin, settings.recordingMax, random);
	UpdateTransfers(state, recording, now);
}

void RecordingArchive::Close(RecordingRecord& recording, Time now)
{
	if (recording.phase)
		now = std::min(now, recording.phase->end);
	for (auto& [_, track] : recording.tracks)
		if (IsOpen(track))
			track.history.back().end = std::max(track.history.back().start, now);
	recording.phase.reset();
}

void RecordingArchive::ChangeMode(State& state, JobRecord& job, bool active, Time now)
{
	job.active = active;
	if (active)
		job.activation = ++state.activation;
	if (!job.modeHistory.empty())
		now = std::max(now, job.modeHistory.back().time);
	job.modeHistory.push_back({now, active});
}

void RecordingArchive::AttachChannelJob(State& state, RecordingRecord& recording, std::string token)
{
	JobRecord job;
	job.token = std::move(token);
	job.recording = recording.token;
	JobSource source{JobSource::Kind::Profile, recording.source->profile, {}};
	for (const auto& [_, track] : recording.tracks)
		if (!Encoding(*recording.source, track.type).empty())
			source.tracks.push_back({track.type, track.token});
	job.sources.push_back(std::move(source));
	recording.channelJob = job.token;
	state.jobs.emplace(job.token, std::move(job));
}

RecordingArchive::RecordingRecord& RecordingArchive::Bind(State& state, Source source)
{
	if (source.channel.empty() || source.profile.empty() || source.videoSource.empty())
		throw std::invalid_argument("Each selected channel requires a valid recording stream");
	const auto found = std::ranges::find_if(state.recordings, [&](const auto& pair) {
		return pair.second.source->channel == source.channel;
	});
	if (found != state.recordings.end())
	{
		if (found->second.source->profile != source.profile)
			throw std::invalid_argument("This recording job is bound to a different profile");
		if (found->second.channelJob.empty())
		{
			if (CountJobs(state, found->first) >= JobsPerRecording)
				throw Fault(Error::MaxJobs, "All job slots for this recording are in use");
			state.profiles.try_emplace(found->second.source->profile, found->second.source);
			AttachChannelJob(state, found->second, Token());
		}
		return found->second;
	}

	utility::media::ReadJpegSettings(source.video);
	RecordingRecord recording;
	recording.token = Token();
	recording.source = std::make_shared<const Source>(std::move(source));
	recording.configuration = ChannelConfiguration(*recording.source);
	for (const auto& type : RecordingTracks(*recording.source))
		recording.tracks.emplace(type, Track{type, type, "Synthetic " + type, {}});
	state.profiles.try_emplace(recording.source->profile, recording.source);
	AttachChannelJob(state, recording, Token());
	return state.recordings.emplace(recording.token, std::move(recording)).first->second;
}

RecordingArchive::Entry RecordingArchive::Start(Source source)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = state_;
	auto& recording = Bind(candidate, std::move(source));
	auto& job = candidate.jobs.at(recording.channelJob);
	if (job.active)
		return Project(candidate, recording, &job);
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	auto random = random_;
	ChangeMode(candidate, job, true, now);
	Open(candidate, recording, now, steady, random);
	auto result = Project(candidate, recording, &job);
	Save(std::move(candidate));
	random_ = random;
	return result;
}

void RecordingArchive::Stop(std::string_view channel)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	auto candidate = state_;
	const auto item = std::ranges::find_if(candidate.recordings, [&](const auto& pair) {
		return pair.second.source->channel == channel;
	});
	if (item == candidate.recordings.end() || item->second.channelJob.empty())
		return;
	auto& job = candidate.jobs.at(item->second.channelJob);
	if (!job.active)
		return;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	ChangeMode(candidate, job, false, now);
	auto random = random_;
	Open(candidate, item->second, now, monotonic_(), random);
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Fill(const std::vector<Source>& sources, Time start, Time end, const Template& settings)
{
	using namespace std::chrono;
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	if (sources.empty())
		throw std::invalid_argument("Select at least one channel");
	if (end <= start || end > now)
		throw std::invalid_argument("The fill period must have positive duration and end at or before the current time");
	start = time_point_cast<Micros>(start);
	end = time_point_cast<Micros>(end);
	if (end <= start)
		throw std::invalid_argument("The fill period must span at least one archive timestamp");
	settings.Validate();
	const auto randomized = settings.kind == Template::Kind::Randomized;
	if (randomized && Micros{Ticks(end) - Ticks(start)} < settings.recordingMin)
		throw std::invalid_argument("The fill period is shorter than the minimum recording duration");

	Advance(steady);
	auto candidate = state_;
	auto random = random_;
	std::set<std::string> selected;
	std::size_t intervalBudget = 100000;
	for (const auto& source : sources)
	{
		if (!selected.insert(source.channel).second)
			throw std::invalid_argument("A channel can only be selected once");
		auto& recording = Bind(candidate, source);
		Close(recording, now);
		std::vector<Interval> intervals;
		if (!randomized)
			intervals.push_back({start, end});
		else
		{
			const auto available = [&](Time point) {
				return duration_cast<seconds>(Micros{Ticks(end) - Ticks(point)});
			};
			auto cursor = start;
			while (available(cursor) >= settings.recordingMin)
			{
				if (intervalBudget == 0)
					throw std::invalid_argument("The fill would generate more than 100000 recording fragments");
				--intervalBudget;
				const auto stop =
						cursor + Draw(settings.recordingMin, std::min(settings.recordingMax, available(cursor)), random);
				intervals.push_back({cursor, stop});
				const auto gap = Draw(settings.gapMin, settings.gapMax, random);
				if (gap > available(stop) - settings.recordingMin)
					break;
				cursor = stop + gap;
			}
		}
		for (auto& [_, track] : recording.tracks)
		{
			const auto encoding = Encoding(*recording.source, track.type);
			if (encoding.empty() || (!track.encoding.empty() && track.encoding != encoding))
				continue;
			track.encoding = encoding;
			std::vector<TrackInterval> history;
			for (const auto& old : track.history)
			{
				if (*old.end <= old.start)
					continue;
				if (old.start < start)
					history.push_back({{old.start, std::min(start, *old.end)}, old.source, old.job});
				if (*old.end > end)
					history.push_back({{std::max(end, old.start), old.end}, old.source, old.job});
			}
			for (const auto& interval : intervals)
				history.push_back({interval, recording.source, recording.channelJob});
			std::ranges::sort(history, {}, &TrackInterval::start);
			track.history = std::move(history);
		}
		recording.recordingTemplate = settings;
		Open(candidate, recording, now, steady, random);
		Prune(recording, now);
	}
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Clear(std::string_view channel)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	auto candidate = state_;
	const auto found = std::ranges::find_if(candidate.recordings, [&](const auto& pair) {
		return pair.second.source->channel == channel;
	});
	if (found == candidate.recordings.end())
		throw std::out_of_range("The channel has no recording");
	auto& recording = found->second;
	for (auto& [_, track] : recording.tracks)
		track.history.clear();
	recording.phase.reset();
	auto random = random_;
	if (const auto job = candidate.jobs.find(recording.channelJob); job != candidate.jobs.end())
	{
		job->second.modeHistory.clear();
	}
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	if (const auto job = candidate.jobs.find(recording.channelJob);
		job != candidate.jobs.end() && job->second.active)
		job->second.modeHistory.push_back({now, true});
	Open(candidate, recording, now, steady, random);
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::SetJobMode(std::string_view token, bool active, const Available& available)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = state_;
	const auto found = candidate.jobs.find(token);
	if (found == candidate.jobs.end())
		throw Fault(Error::NoJob, "Recording job does not exist");
	auto& job = found->second;
	auto& recording = candidate.recordings.at(job.recording);
	if (job.active == active)
		return;
	if (active && available && recording.channelJob == token &&
		!available(recording.source->channel, recording.source->profile))
		throw std::invalid_argument("The recording job source is unavailable");
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	auto random = random_;
	ChangeMode(candidate, job, active, now);
	Open(candidate, recording, now, steady, random);
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Suspend()
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	auto candidate = state_;
	candidate.running = false;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	bool changed = false;
	for (auto& [_, recording] : candidate.recordings)
		if (recording.phase || std::ranges::any_of(recording.tracks, [](const auto& pair) { return IsOpen(pair.second); }))
		{
			Close(recording, now);
			changed = true;
		}
	if (changed)
		Save(std::move(candidate));
	else
		state_.running = false;
}

void RecordingArchive::Resume(const Available& available)
{
	std::lock_guard lock(mutex_);
	auto candidate = state_;
	candidate.running = true;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	const auto steady = monotonic_();
	auto random = random_;
	for (auto& [_, recording] : candidate.recordings)
	{
		if (available && !recording.source->channel.empty())
		{
			const auto job = candidate.jobs.find(recording.channelJob);
			if (available(recording.source->channel, recording.source->profile))
				candidate.profiles.try_emplace(recording.source->profile, recording.source);
			else if (job != candidate.jobs.end() && job->second.active)
				ChangeMode(candidate, job->second, false, now);
		}
		Open(candidate, recording, now, steady, random);
	}
	if (std::ranges::any_of(state_.jobs, [](const auto& pair) { return pair.second.active; }))
	{
		Save(std::move(candidate));
		random_ = random;
	}
	else
		state_.running = true;
}

bool RecordingArchive::HasSavedArchive() const
{
	return std::filesystem::exists(path_);
}

void RecordingArchive::InitializeContinuous(const std::vector<Source>& sources)
{
	std::lock_guard lock(mutex_);
	if (HasSavedArchive())
		return;

	auto candidate = state_;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	const auto steady = monotonic_();
	auto random = random_;
	for (const auto& source : sources)
	{
		auto& recording = Bind(candidate, source);
		for (auto& [_, track] : recording.tracks)
			track.history.push_back({{now - std::chrono::hours(24), now}, recording.source, recording.channelJob});
		ChangeMode(candidate, candidate.jobs.at(recording.channelJob), true, now);
		Open(candidate, recording, now, steady, random);
	}
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Advance(Steady::time_point steady)
{
	if (steady < retryAt_ || std::ranges::none_of(state_.recordings, [&](const auto& pair) {
			return pair.second.configuration.retention > Micros::zero() || pair.second.configuration.retentionMonths ||
				(pair.second.phase && pair.second.phase->deadline <= steady);
		}))
		return;

	try
	{
		auto candidate = state_;
		auto random = random_;
		const auto now = std::chrono::time_point_cast<Micros>(clock_());
		bool changed = false;
		for (auto& [_, entry] : candidate.recordings)
		{
			const auto& settings = entry.recordingTemplate;
			while (entry.phase && entry.phase->deadline <= steady)
			{
				changed = true;
				const auto boundary = *entry.phase;
				if (boundary.recording)
					Schedule(entry, boundary.end, boundary.deadline, false, settings.gapMin, settings.gapMax, random);
				else
					Schedule(entry, boundary.end, boundary.deadline, true, settings.recordingMin,
							 settings.recordingMax, random);
				UpdateTransfers(candidate, entry, boundary.end);
			}
			changed |= Prune(entry, now);
		}
		if (changed)
		{
			Save(std::move(candidate));
			random_ = random;
		}
		retryAt_ = Steady::time_point::min();
	}
	catch (const std::exception& error)
	{
		retryAt_ = steady + std::chrono::seconds{1};
		if (phaseError_)
			phaseError_(error.what());
	}
}

void RecordingArchive::Run(std::stop_token stop)
{
	std::unique_lock lock(mutex_);
	while (!stop.stop_requested())
	{
		Advance(monotonic_());
		auto deadline = Steady::time_point::max();
		for (const auto& [_, entry] : state_.recordings)
		{
			if (entry.phase)
				deadline = std::min(deadline, entry.phase->deadline);
			if (entry.configuration.retention > Micros::zero() || entry.configuration.retentionMonths)
				deadline = std::min(deadline, monotonic_() + std::chrono::seconds{1});
		}
		const auto revision = revision_;
		const auto changed = [&] { return revision_ != revision; };
		if (deadline == Steady::time_point::max())
			phaseChanged_.wait(lock, stop, changed);
		else
			phaseChanged_.wait_until(lock, stop, std::max(deadline, retryAt_), changed);
	}
}

void RecordingArchive::Observe(Observer observer)
{
	std::lock_guard lock(mutex_);
	observer_ = std::move(observer);
}

std::vector<RecordingArchive::Change> RecordingArchive::JobStateSnapshot()
{
	std::lock_guard lock(mutex_);
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	std::vector<Change> result;
	for (const auto& [token, job] : state_.jobs)
		result.push_back({.kind = Change::Kind::JobState, .time = now, .identity = token,
			.propertyOperation = "Initialized", .job = job, .jobState = JobStatus(state_, job)});
	return result;
}

std::vector<RecordingArchive::Change> RecordingArchive::Changes(const State& candidate, Time now) const
{
	using Kind = Change::Kind;
	std::vector<Change> result;
	const View view{now, {}};
	const auto coverage = [&](const RecordingRecord& recording, const Track& track) {
		Entry window;
		window.phase = recording.phase;
		return view.Coverage(window, track);
	};
	const auto removed = [&](const std::string& recording, const std::string& track,
							 const std::vector<Span>& before, const std::vector<Span>& after) {
		std::size_t next = 0;
		for (const auto& span : before)
		{
			auto cursor = span.start;
			while (next < after.size() && after[next].end <= cursor)
				++next;
			for (auto index = next; index < after.size() && after[index].start < span.end; ++index)
			{
				const auto& retained = after[index];
				if (cursor < retained.start)
					result.push_back({.kind = Kind::DeleteTrackData, .time = now, .recording = recording,
						.track = track, .deleted = Interval{cursor, retained.start}});
				cursor = std::max(cursor, retained.end);
			}
			if (cursor < span.end)
				result.push_back({.kind = Kind::DeleteTrackData, .time = now, .recording = recording,
					.track = track, .deleted = Interval{cursor, span.end}});
		}
	};
	for (const auto& [token, recording] : state_.recordings)
	{
		const auto replacement = candidate.recordings.find(token);
		const bool deleted = replacement == candidate.recordings.end();
		for (const auto& [tag, track] : recording.tracks)
		{
			const auto* next = deleted ? nullptr : [&]() -> const Track* {
				const auto found = replacement->second.tracks.find(tag);
				return found == replacement->second.tracks.end() ? nullptr : &found->second;
			}();
			if (!next || !std::ranges::equal(track.history, next->history, [](const auto& a, const auto& b) {
				return a.start == b.start && a.end == b.end;
			}))
				removed(token, tag, coverage(recording, track),
						next ? coverage(replacement->second, *next) : std::vector<Span>{});
			if (!next)
				result.push_back({.kind = Kind::DeleteTrack, .time = now, .recording = token, .track = tag});
			else if (track.description != next->description)
				result.push_back({.kind = Kind::TrackConfiguration, .time = now, .recording = token, .track = tag,
					.trackConfiguration = Track{tag, next->type, next->description}});
		}
		if (deleted)
			result.push_back({.kind = Kind::DeleteRecording, .time = now, .recording = token});
		else if (recording.configuration != replacement->second.configuration)
			result.push_back({.kind = Kind::RecordingConfiguration, .time = now, .recording = token,
				.configuration = replacement->second.configuration});
	}
	for (const auto& [token, recording] : candidate.recordings)
	{
		const auto previous = state_.recordings.find(token);
		if (previous == state_.recordings.end())
			result.push_back({.kind = Kind::CreateRecording, .time = now, .recording = token});
		for (const auto& [tag, _] : recording.tracks)
			if (previous == state_.recordings.end() || !previous->second.tracks.contains(tag))
				result.push_back({.kind = Kind::CreateTrack, .time = now, .recording = token, .track = tag});
	}
	for (const auto& [token, job] : candidate.jobs)
	{
		const auto previous = state_.jobs.find(token);
		const auto state = JobStatus(candidate, job);
		if (previous != state_.jobs.end() &&
			(job.active != previous->second.active || job.priority != previous->second.priority ||
			 job.sources != previous->second.sources))
			result.push_back({.kind = Kind::JobConfiguration, .time = now, .identity = token, .job = job});
		if (previous == state_.jobs.end() || state != JobStatus(state_, previous->second))
			result.push_back({.kind = Kind::JobState, .time = now, .identity = token,
				.propertyOperation = previous == state_.jobs.end() ? "Initialized" : "Changed", .job = job, .jobState = state});
	}
	for (const auto& [token, job] : state_.jobs)
		if (!candidate.jobs.contains(token))
			result.push_back({.kind = Kind::JobState, .time = now, .identity = token, .propertyOperation = "Deleted",
				.job = job, .jobState = JobStatus(state_, job)});
	for (const auto& [token, receiver] : candidate.receivers)
		if (const auto previous = state_.receivers.find(token);
			previous != state_.receivers.end() && previous->second.state != receiver.state)
			result.push_back({.kind = Kind::ReceiverState, .time = now, .identity = token, .receiver = receiver});
	return result;
}

void RecordingArchive::Publish(std::vector<Change> changes) const
{
	for (auto& change : changes)
		try
		{
			observer_(std::move(change));
		}
		catch (const std::exception& error)
		{
			if (phaseError_)
				phaseError_(error.what());
		}
}

void RecordingArchive::Save(State candidate, std::string_view failedReceiver)
{
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	auto changes = observer_ ? Changes(candidate, now) : std::vector<Change>{};
	if (observer_ && !failedReceiver.empty())
	{
		const auto& receiver = candidate.receivers.find(failedReceiver)->second;
		changes.push_back({.kind = Change::Kind::ReceiverFailure, .time = now, .identity = receiver.token,
			.receiver = receiver});
	}
	Tree root, recordings, jobs, receivers;
	root.put("version", 1);
	for (const auto& [_, recording] : candidate.recordings)
	{
		Tree node, tracks, sources;
		std::map<const Source*, std::size_t> sourceIndices;
		const auto sourceIndex = [&](const std::shared_ptr<const Source>& source) {
			const auto [item, added] = sourceIndices.try_emplace(source.get(), sourceIndices.size());
			if (added)
				sources.push_back({"", WriteSource(*source)});
			return item->second;
		};
		node.put("token", recording.token);
		node.put("channelJob", recording.channelJob);
		node.put("source", sourceIndex(recording.source));
		node.put_child("configuration", WriteConfiguration(recording.configuration));
		WriteTemplate(node, recording.recordingTemplate);
		for (const auto& [_, track] : recording.tracks)
		{
			Tree value, history;
			value.put("token", track.token);
			value.put("type", track.type);
			value.put("description", track.description);
			value.put("encoding", track.encoding);
			for (const auto& interval : track.history)
			{
				Tree item;
				item.put("start", Ticks(interval.start));
				if (interval.end)
					item.put("end", Ticks(*interval.end));
				item.put("job", interval.job);
				item.put("source", sourceIndex(interval.source));
				history.push_back({"", std::move(item)});
			}
			value.put_child("history", history);
			tracks.push_back({"", std::move(value)});
		}
		node.put_child("tracks", tracks);
		node.put_child("sources", sources);
		recordings.push_back({"", std::move(node)});
	}
	for (const auto& [_, job] : candidate.jobs)
	{
		Tree node, sources;
		node.put("token", job.token);
		node.put("recording", job.recording);
		node.put("active", job.active);
		node.put("priority", job.priority);
		node.put("activation", job.activation);
		node.put_child("modeHistory", WriteModeHistory(job.modeHistory));
		for (const auto& source : job.sources)
		{
			Tree value, mappings;
			value.put("kind", source.kind == JobSource::Kind::Receiver ? "receiver" : "profile");
			value.put("token", source.token);
			value.put("implicit", source.implicit);
			for (const auto& mapping : source.tracks)
			{
				Tree item;
				item.put("sourceTag", mapping.sourceTag);
				item.put("destination", mapping.destination);
				mappings.push_back({"", std::move(item)});
			}
			value.put_child("tracks", mappings);
			sources.push_back({"", std::move(value)});
		}
		node.put_child("sources", sources);
		jobs.push_back({"", std::move(node)});
	}
	for (const auto& [_, receiver] : candidate.receivers)
	{
		Tree node;
		node.put("token", receiver.token);
		node.put("mode", receiver.configuration.mode);
		node.put("uri", receiver.configuration.uri);
		node.put("transport", receiver.configuration.transport);
		node.put("automatic", receiver.automatic);
		receivers.push_back({"", std::move(node)});
	}
	root.put_child("recordings", recordings);
	root.put_child("jobs", jobs);
	root.put_child("receivers", receivers);
	std::ostringstream json;
	boost::property_tree::write_json(json, root);
	utility::media::ConfigsReaderWriter(path_).SaveJson(json.str());
	state_ = std::move(candidate);
	++revision_;
	phaseChanged_.notify_all();
	Publish(std::move(changes));
}
} // namespace osrv
