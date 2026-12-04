#include "RecordingArchive.h"
#include "../utility/DateTime.hpp"
#include "../utility/MediaProfilesManager.h"
#include "../utility/VideoEncoding.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <algorithm>
#include <filesystem>
#include <set>
#include <sstream>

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

bool IsOpen(const RecordingArchive::Entry& entry)
{
	return !entry.intervals.empty() && !entry.intervals.back().end;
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

Tree RecordingSourceXml(const RecordingArchive::Source& source)
{
	Tree result;
	result.put("tt:SourceId", "urn:onvif-emulator:channel:" + source.channel);
	result.put("tt:Name", source.name);
	result.put("tt:Location", "");
	result.put("tt:Description", "Synthetic channel " + source.name);
	result.put("tt:Address", source.address);
	result.put("tt:VideoSourceToken", source.videoSource);
	return result;
}

RecordingArchive::RecordingArchive(std::string path, Clock clock, std::mt19937_64 random,
								   SteadyClock monotonic, PhaseError phaseError)
	: path_(std::move(path)), clock_(std::move(clock)), monotonic_(std::move(monotonic)),
	  phaseError_(std::move(phaseError)), random_(std::move(random))
{
	if (!HasSavedArchive())
		return;
	Tree document;
	boost::property_tree::read_json(path_, document);
	for (const auto& [channel, node] : document.get_child("recordings"))
	{
		Entry entry;
		entry.token = node.get<std::string>("token");
		entry.jobToken = node.get<std::string>("job");
		entry.active = node.get<bool>("active");
		entry.source.channel = channel;
		entry.source.profile = node.get<std::string>("source.profile");
		entry.source.videoSource = node.get<std::string>("source.videoSource");
		entry.source.name = node.get<std::string>("source.name");
		entry.source.address = node.get<std::string>("source.address");
		entry.source.video = node.get_child("source.video");
		utility::media::ReadJpegSettings(entry.source.video);
		if (auto audio = node.get_child_optional("source.audio"))
			entry.source.audio = *audio;
		entry.source.metadata = node.get<bool>("source.metadata", false);
		auto& settings = entry.recordingTemplate;
		const auto kind = node.get<std::string>("template.kind", "continuous");
		if (kind == "randomized")
		{
			using Seconds = std::chrono::seconds;
			settings.kind = Template::Kind::Randomized;
			settings.recordingMin = Seconds{node.get<long long>("template.recordingMin")};
			settings.recordingMax = Seconds{node.get<long long>("template.recordingMax")};
			settings.gapMin = Seconds{node.get<long long>("template.gapMin")};
			settings.gapMax = Seconds{node.get<long long>("template.gapMax")};
		}
		else if (kind != "continuous")
			throw std::runtime_error("Unknown recording archive template");
		settings.Validate();
		if (const auto history = node.get_child_optional("modeHistory"))
			for (const auto& [_, value] : *history)
				entry.modeHistory.push_back({ReadTime(value, "time"), value.get<bool>("active")});
		for (const auto& [_, value] : node.get_child("intervals"))
		{
			Interval interval{ReadTime(value, "start"), {}};
			if (value.get_child_optional("end"))
				interval.end = ReadTime(value, "end");
			else
				interval.end = interval.start;
			entry.intervals.push_back(interval);
		}
		if (entry.token.empty() || entry.jobToken.empty())
			throw std::runtime_error("Recording archive contains an invalid recording");
		if (!entries_.emplace(channel, std::move(entry)).second)
			throw std::runtime_error("Duplicate channel in recording archive");
	}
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
	result.entries.reserve(entries_.size());
	for (const auto& [_, entry] : entries_)
		result.entries.push_back(entry);
	return result;
}

std::vector<RecordingArchive::Entry> RecordingArchive::Snapshot()
{
	return Read().entries;
}

std::vector<RecordingArchive::Span> RecordingArchive::View::Coverage(const Entry& entry) const
{
	std::vector<Span> spans;
	for (const auto& interval : entry.intervals)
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
		if (end > interval.start)
			spans.push_back({interval.start, end, !interval.end && (!entry.phase || now < entry.phase->end)});
	}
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

std::optional<RecordingArchive::Entry> RecordingArchive::Recording(std::string_view token)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	const auto found = std::ranges::find_if(entries_, [&](const auto& pair) { return pair.second.token == token; });
	return found == entries_.end() ? std::nullopt : std::optional{found->second};
}

std::optional<RecordingArchive::Entry> RecordingArchive::Job(std::string_view token)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	const auto found = std::ranges::find_if(entries_, [&](const auto& pair) { return pair.second.jobToken == token; });
	return found == entries_.end() ? std::nullopt : std::optional{found->second};
}

void RecordingArchive::Schedule(Entry& entry, Time now, Steady::time_point steady, std::chrono::seconds minimum,
								std::chrono::seconds maximum, std::mt19937_64& random)
{
	const auto duration = Draw(minimum, maximum, random);
	const auto limit = std::chrono::duration_cast<Steady::duration>(duration);
	const auto utcLimit = std::chrono::duration_cast<Time::duration>(duration);
	if (now > Time::max() - utcLimit || steady > Steady::time_point::max() - limit)
		throw std::invalid_argument("The recording phase exceeds the supported timestamp range");
	entry.phase = Entry::Phase{now + utcLimit, steady + limit};
}

void RecordingArchive::Open(Entry& entry, Time now, Steady::time_point steady, std::mt19937_64& random)
{
	if (!IsOpen(entry))
	{
		const auto& settings = entry.recordingTemplate;
		if (settings.kind == Template::Kind::Randomized)
			Schedule(entry, now, steady, settings.recordingMin, settings.recordingMax, random);
		entry.intervals.push_back({now, {}});
	}
}

void RecordingArchive::Close(Entry& entry, Time now)
{
	if (IsOpen(entry))
	{
		if (entry.phase)
			now = std::min(now, entry.phase->end);
		entry.intervals.back().end = std::max(entry.intervals.back().start, now);
	}
	entry.phase.reset();
}

void RecordingArchive::ChangeMode(Entry& entry, bool active, Time now)
{
	entry.active = active;
	if (!entry.modeHistory.empty())
		now = std::max(now, entry.modeHistory.back().time);
	entry.modeHistory.push_back({now, active});
}

RecordingArchive::Entry& RecordingArchive::Bind(Entries& entries, Source source)
{
	if (source.channel.empty() || source.profile.empty() || source.videoSource.empty())
		throw std::invalid_argument("Each selected channel requires a valid recording stream");
	auto [item, added] = entries.try_emplace(source.channel);
	auto& entry = item->second;
	if (added)
	{
		utility::media::ReadJpegSettings(source.video);
		entry.token = Token();
		entry.jobToken = Token();
		entry.source = std::move(source);
	}
	else if (entry.source.profile != source.profile)
		throw std::invalid_argument("This recording job is bound to a different profile");
	return entry;
}

RecordingArchive::Entry RecordingArchive::Start(Source source)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = entries_;
	auto& entry = Bind(candidate, std::move(source));
	if (entry.active)
		return entry;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	auto random = random_;
	ChangeMode(entry, true, now);
	Open(entry, now, steady, random);
	auto result = entry;
	Save(std::move(candidate));
	random_ = random;
	return result;
}

void RecordingArchive::Stop(std::string_view channel)
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	auto candidate = entries_;
	const auto item = candidate.find(channel);
	if (item == candidate.end() || !item->second.active)
		return;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	ChangeMode(item->second, false, now);
	Close(item->second, now);
	Save(std::move(candidate));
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
	auto candidate = entries_;
	auto random = random_;
	std::set<std::string> selected;
	std::size_t intervalBudget = 100000;
	for (const auto& source : sources)
	{
		if (!selected.insert(source.channel).second)
			throw std::invalid_argument("A channel can only be selected once");
		auto& entry = Bind(candidate, source);
		Close(entry, now);
		std::vector<Interval> intervals;
		for (const auto& old : entry.intervals)
		{
			if (*old.end <= old.start)
				continue;
			if (old.start < start)
				intervals.push_back({old.start, std::min(start, *old.end)});
			if (*old.end > end)
				intervals.push_back({std::max(end, old.start), old.end});
		}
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
		std::ranges::sort(intervals, {}, &Interval::start);
		entry.intervals = std::move(intervals);
		entry.recordingTemplate = settings;
		if (entry.active)
			Open(entry, now, steady, random);
	}
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Clear(std::string_view channel)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	auto candidate = entries_;
	const auto found = candidate.find(channel);
	if (found == candidate.end())
		throw std::out_of_range("The channel has no recording");
	auto& entry = found->second;
	entry.intervals.clear();
	entry.modeHistory.clear();
	entry.phase.reset();
	auto random = random_;
	if (entry.active)
	{
		const auto now = std::chrono::time_point_cast<Micros>(clock_());
		ChangeMode(entry, true, now);
		Open(entry, now, steady, random);
	}
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::SetJobMode(std::string_view token, bool active, const Available& available)
{
	std::lock_guard lock(mutex_);
	const auto steady = monotonic_();
	Advance(steady);
	auto candidate = entries_;
	const auto item = std::ranges::find_if(candidate, [&](const auto& pair) { return pair.second.jobToken == token; });
	if (item == candidate.end())
		throw std::out_of_range("Recording job does not exist");
	auto& entry = item->second;
	if (entry.active == active)
		return;
	if (active && !available(entry.source.channel, entry.source.profile))
		throw std::invalid_argument("The recording job source is unavailable");
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	auto random = random_;
	ChangeMode(entry, active, now);
	if (active)
		Open(entry, now, steady, random);
	else
		Close(entry, now);
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Suspend()
{
	std::lock_guard lock(mutex_);
	Advance(monotonic_());
	auto candidate = entries_;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	bool changed = false;
	for (auto& [_, entry] : candidate)
		if (IsOpen(entry) || entry.phase)
		{
			Close(entry, now);
			changed = true;
		}
	if (changed)
		Save(std::move(candidate));
}

void RecordingArchive::Resume(const Available& available)
{
	std::lock_guard lock(mutex_);
	auto candidate = entries_;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	const auto steady = monotonic_();
	auto random = random_;
	bool changed = false;
	for (auto& [channel, entry] : candidate)
		if (entry.active)
		{
			if (available(channel, entry.source.profile))
				Open(entry, now, steady, random);
			else
				ChangeMode(entry, false, now);
			changed = true;
		}
	if (changed)
	{
		Save(std::move(candidate));
		random_ = random;
	}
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

	Entries candidate;
	const auto now = std::chrono::time_point_cast<Micros>(clock_());
	const auto steady = monotonic_();
	auto random = random_;
	for (const auto& source : sources)
	{
		auto& entry = Bind(candidate, source);
		entry.intervals.push_back({now - std::chrono::hours(24), now});
		ChangeMode(entry, true, now);
		Open(entry, now, steady, random);
	}
	Save(std::move(candidate));
	random_ = random;
}

void RecordingArchive::Advance(Steady::time_point steady)
{
	if (steady < retryAt_ || std::ranges::none_of(entries_, [&](const auto& pair) {
			return pair.second.phase && pair.second.phase->deadline <= steady;
		}))
		return;

	try
	{
		auto candidate = entries_;
		auto random = random_;
		for (auto& [_, entry] : candidate)
		{
			const auto& settings = entry.recordingTemplate;
			while (entry.phase && entry.phase->deadline <= steady)
			{
				const auto boundary = *entry.phase;
				if (IsOpen(entry))
				{
					Close(entry, boundary.end);
					Schedule(entry, boundary.end, boundary.deadline, settings.gapMin, settings.gapMax, random);
				}
				else
					Open(entry, boundary.end, boundary.deadline, random);
			}
		}
		Save(std::move(candidate));
		random_ = random;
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
		for (const auto& [_, entry] : entries_)
			if (entry.phase)
				deadline = std::min(deadline, entry.phase->deadline);
		const auto revision = revision_;
		const auto changed = [&] { return revision_ != revision; };
		if (deadline == Steady::time_point::max())
			phaseChanged_.wait(lock, stop, changed);
		else
			phaseChanged_.wait_until(lock, stop, std::max(deadline, retryAt_), changed);
	}
}

void RecordingArchive::Save(Entries candidate)
{
	Tree root, recordings;
	for (const auto& [channel, entry] : candidate)
	{
		Tree node, intervals, history;
		node.put("token", entry.token);
		node.put("job", entry.jobToken);
		node.put("active", entry.active);
		node.put("source.profile", entry.source.profile);
		node.put("source.videoSource", entry.source.videoSource);
		node.put("source.name", entry.source.name);
		node.put("source.address", entry.source.address);
		node.put_child("source.video", entry.source.video);
		if (entry.source.audio)
			node.put_child("source.audio", *entry.source.audio);
		node.put("source.metadata", entry.source.metadata);
		const auto& settings = entry.recordingTemplate;
		const bool randomized = settings.kind == Template::Kind::Randomized;
		node.put("template.kind", randomized ? "randomized" : "continuous");
		if (randomized)
		{
			node.put("template.recordingMin", settings.recordingMin.count());
			node.put("template.recordingMax", settings.recordingMax.count());
			node.put("template.gapMin", settings.gapMin.count());
			node.put("template.gapMax", settings.gapMax.count());
		}
		for (const auto& change : entry.modeHistory)
		{
			Tree item;
			item.put("time", Ticks(change.time));
			item.put("active", change.active);
			history.push_back({"", item});
		}
		node.put_child("modeHistory", history);
		for (const auto& interval : entry.intervals)
		{
			Tree item;
			item.put("start", Ticks(interval.start));
			if (interval.end)
				item.put("end", Ticks(*interval.end));
			intervals.push_back({"", item});
		}
		node.put_child("intervals", intervals);
		recordings.push_back({channel, node});
	}
	root.put_child("recordings", recordings);
	std::ostringstream json;
	boost::property_tree::write_json(json, root);
	utility::media::ConfigsReaderWriter(path_).SaveJson(json.str());
	entries_.swap(candidate);
	++revision_;
	phaseChanged_.notify_all();
}
} // namespace osrv
