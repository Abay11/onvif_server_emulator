#pragma once

#include <boost/property_tree/ptree.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace osrv
{
class RecordingArchive
{
public:
	using Time = std::chrono::system_clock::time_point;
	using Clock = std::function<Time()>;
	using Steady = std::chrono::steady_clock;
	using SteadyClock = std::function<Steady::time_point()>;
	using PhaseError = std::function<void(const std::string&)>;
	using Available = std::function<bool(const std::string&, const std::string&)>;
	using Tree = boost::property_tree::ptree;

	struct Source
	{
		std::string channel, profile, videoSource, name, address;
		Tree video;
		std::optional<Tree> audio;
		bool metadata = false;
	};
	struct Interval
	{
		Time start;
		std::optional<Time> end;
	};
	struct Template
	{
		enum class Kind { Continuous, Randomized };
		Kind kind = Kind::Continuous;
		std::chrono::seconds recordingMin{}, recordingMax{}, gapMin{}, gapMax{};

		void Validate() const;
	};
	struct ModeChange
	{
		Time time;
		bool active;
	};
	struct Entry
	{
		std::string token, jobToken;
		Source source;
		bool active = false;
		std::vector<Interval> intervals;
		Template recordingTemplate;
		std::vector<ModeChange> modeHistory;
		struct Phase
		{
			Time end;
			Steady::time_point deadline;
		};
		std::optional<Phase> phase;
	};
	struct Span
	{
		Time start, end;
		bool open;

		bool Contains(Time time) const { return start <= time && time < end; }
	};
	struct View
	{
		Time now;
		std::vector<Entry> entries;

		std::vector<Span> Coverage(const Entry& entry) const;
	};

	explicit RecordingArchive(std::string path, Clock clock = std::chrono::system_clock::now,
							  std::mt19937_64 random = std::mt19937_64{std::random_device{}()},
							  SteadyClock monotonic = Steady::now, PhaseError phaseError = {});
	View Read();
	std::vector<Entry> Snapshot();
	std::optional<Entry> Recording(std::string_view token);
	std::optional<Entry> Job(std::string_view token);
	Entry Start(Source source);
	void Stop(std::string_view channel);
	void Fill(const std::vector<Source>& sources, Time start, Time end, const Template& settings);
	void Clear(std::string_view channel);
	void SetJobMode(std::string_view token, bool active, const Available& available);
	void Suspend();
	void Resume(const Available& available);
	void InitializeContinuous(const std::vector<Source>& sources);
	bool HasSavedArchive() const;
	void Run(std::stop_token stop);
	Time Now() const
	{
		return clock_();
	}

private:
	using Entries = std::map<std::string, Entry, std::less<>>;
	void Save(Entries candidate);
	static void Close(Entry& entry, Time now);
	static void Open(Entry& entry, Time now, Steady::time_point steady, std::mt19937_64& random);
	static void Schedule(Entry& entry, Time now, Steady::time_point steady, std::chrono::seconds minimum,
						 std::chrono::seconds maximum, std::mt19937_64& random);
	void Advance(Steady::time_point steady);
	static void ChangeMode(Entry& entry, bool active, Time now);
	static Entry& Bind(Entries& entries, Source source);

	const std::string path_;
	const Clock clock_;
	const SteadyClock monotonic_;
	const PhaseError phaseError_;
	std::mutex mutex_;
	std::condition_variable_any phaseChanged_;
	std::size_t revision_ = 0;
	Steady::time_point retryAt_ = Steady::time_point::min();
	Entries entries_;
	std::mt19937_64 random_;
};
std::string RecordingUtc(RecordingArchive::Time time);
std::vector<std::string> RecordingTracks(const RecordingArchive::Source& source);
RecordingArchive::Tree RecordingSourceXml(const RecordingArchive::Source& source);
} // namespace osrv
