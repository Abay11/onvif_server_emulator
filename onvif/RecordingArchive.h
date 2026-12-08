#pragma once

#include <boost/property_tree/ptree.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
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
		std::string tag;
		bool operator==(const Source&) const = default;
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
	struct TrackInterval : Interval
	{
		std::shared_ptr<const Source> source;
		std::string job;
	};
	struct Track
	{
		std::string token, type, description;
		std::vector<TrackInterval> history;
		std::string encoding;
	};
	struct Configuration
	{
		std::string sourceId, name, location, description, address, videoSource, content;
		std::chrono::microseconds retention{};
		unsigned retentionMonths = 0;
		bool operator==(const Configuration&) const = default;
	};
	enum class Error
	{
		NoRecording, NoTrack, NoJob, MaxRecordings, MaxTracks, MaxJobs, NoReceiver, MaxReceivers,
		ReceiverInUse, BadConfiguration
	};
	struct Fault : std::runtime_error
	{
		Fault(Error reason, const char* message) : std::runtime_error(message), reason(reason) {}
		Error reason;
	};
	struct Mapping
	{
		std::string sourceTag, destination;
		bool operator==(const Mapping&) const = default;
	};
	struct JobSource
	{
		enum class Kind { Profile, Receiver };
		Kind kind = Kind::Profile;
		std::string token;
		std::vector<Mapping> tracks;
		bool autoCreate = false;
		bool implicit = false;
		bool operator==(const JobSource&) const = default;
	};
	struct JobRecord
	{
		std::string token, recording;
		bool active = false;
		unsigned priority = 0;
		std::uint64_t activation = 0;
		std::vector<JobSource> sources;
		std::vector<ModeChange> modeHistory;
	};
	struct ReceiverRecord
	{
		std::string token;
		struct Configuration
		{
			std::string mode = "AutoConnect", uri, transport = "UDP";
		} configuration;
		bool automatic = false;
		std::uint64_t revision = 0;
		std::vector<std::shared_ptr<const Source>> streams;
		bool demanded = false;
		std::string state = "NotConnected";
	};
	struct Phase
	{
		Time end;
		Steady::time_point deadline;
		bool recording = true;
	};
	enum class Transfer { Idle, Active, PartiallyActive, Error };
	struct TrackState
	{
		Mapping mapping;
		Transfer state;
		std::string error;
		bool operator==(const TrackState&) const = default;
	};
	struct SourceState
	{
		JobSource source;
		Transfer state;
		std::vector<TrackState> tracks;
		bool operator==(const SourceState&) const = default;
	};
	struct JobState
	{
		Transfer state;
		std::vector<SourceState> sources;
		bool operator==(const JobState&) const = default;
	};
	struct Change
	{
		enum class Kind
		{
			CreateRecording, DeleteRecording, CreateTrack, DeleteTrack, DeleteTrackData, RecordingConfiguration,
			TrackConfiguration, JobConfiguration, JobState, ReceiverState, ReceiverFailure
		};
		Kind kind;
		Time time;
		std::string recording, track, identity, propertyOperation;
		std::optional<Configuration> configuration;
		std::optional<Track> trackConfiguration;
		std::optional<JobRecord> job;
		std::optional<JobState> jobState;
		std::optional<ReceiverRecord> receiver;
		std::optional<Interval> deleted;
	};
	using Observer = std::function<void(Change)>;
	struct Entry
	{
		std::string token, jobToken;
		Source source;
		bool active = false;
		std::vector<Interval> intervals;
		Template recordingTemplate;
		std::vector<ModeChange> modeHistory;
		std::optional<Phase> phase;
		std::map<std::string, Track, std::less<>> tracks;
		Configuration configuration;
		bool recordingActive = false;
		Transfer channelState = Transfer::Idle;
		std::vector<JobSource> sources;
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
		std::vector<Span> Coverage(const Entry& entry, const Track& track) const;
		std::optional<Span> AvailableSpan(const Entry& entry, const Interval& interval) const;
	};

	explicit RecordingArchive(std::string path, Clock clock = std::chrono::system_clock::now,
							  std::mt19937_64 random = std::mt19937_64{std::random_device{}()},
							  SteadyClock monotonic = Steady::now, PhaseError phaseError = {},
							  std::size_t standaloneCapacity = 16);
	View Read();
	std::vector<Entry> Snapshot();
	std::optional<Entry> Recording(std::string_view token);
	std::optional<Entry> Job(std::string_view token);
	std::string CreateRecording(Configuration configuration);
	void SetRecordingConfiguration(std::string_view token, Configuration configuration);
	void DeleteRecording(std::string_view token);
	std::string CreateTrack(std::string_view token, const std::string& type, std::string description);
	void SetTrackDescription(std::string_view token, std::string_view track, std::string description);
	void DeleteTrack(std::string_view token, std::string_view track);
	void SetProfiles(std::vector<Source> sources);
	JobRecord CreateJob(JobRecord job, const std::optional<std::string>& defaultReceiverUri = std::nullopt);
	JobRecord SetJobConfiguration(std::string_view token, JobRecord job,
								  const std::optional<std::string>& defaultReceiverUri = std::nullopt);
	void DeleteJob(std::string_view token);
	std::vector<JobRecord> Jobs();
	JobRecord GetJob(std::string_view token);
	JobState GetJobState(std::string_view token);
	std::size_t SpareJobs(std::string_view recording);
	std::vector<ReceiverRecord> Receivers();
	ReceiverRecord GetReceiver(std::string_view token);
	ReceiverRecord CreateReceiver(ReceiverRecord::Configuration configuration);
	void ConfigureReceiver(std::string_view token, ReceiverRecord::Configuration configuration);
	void SetReceiverMode(std::string_view token, std::string mode);
	void DeleteReceiver(std::string_view token);
	bool SetReceiverMedia(std::string_view token, std::uint64_t revision, std::optional<Source> media,
						  std::string connectionState = {});
	bool SetReceiverStreams(std::string_view token, std::uint64_t revision, std::vector<Source> streams,
							 std::string connectionState, bool failed = false);
	void Observe(Observer observer);
	std::vector<Change> JobStateSnapshot();
	static constexpr std::size_t JobsPerRecording = 2;
	static constexpr std::size_t ReceiverCapacity = 32;
	std::size_t StandaloneCapacity() const { return standaloneCapacity_; }
	static bool CanSupply(const Source& source, const Track& track);
	Entry Start(Source source);
	void Stop(std::string_view channel);
	void Fill(const std::vector<Source>& sources, Time start, Time end, const Template& settings);
	void Clear(std::string_view channel);
	void SetJobMode(std::string_view token, bool active, const Available& available = {});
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
	struct RecordingRecord
	{
		std::string token, channelJob;
		std::shared_ptr<const Source> source;
		Template recordingTemplate;
		std::optional<Phase> phase;
		std::map<std::string, Track, std::less<>> tracks;
		Configuration configuration;
	};
	struct State
	{
		std::map<std::string, RecordingRecord, std::less<>> recordings;
		std::map<std::string, JobRecord, std::less<>> jobs;
		std::map<std::string, ReceiverRecord, std::less<>> receivers;
		std::map<std::string, std::shared_ptr<const Source>, std::less<>> profiles;
		std::uint64_t activation = 0;
		bool running = true;
	};
	void LoadLegacy(const Tree& document);
	void Load(const Tree& document);
	void Save(State candidate, std::string_view failedReceiver = {});
	std::vector<Change> Changes(const State& candidate, Time now) const;
	void Publish(std::vector<Change> changes) const;
	static RecordingRecord& RequireRecording(State& state, std::string_view token);
	static Track& RequireTrack(RecordingRecord& recording, std::string_view token);
	static void ReleaseReceivers(State& state);
	static ReceiverRecord& RequireReceiver(State& state, std::string_view token);
	static void ChangeReceiver(State& state, ReceiverRecord& receiver, ReceiverRecord::Configuration configuration,
							   Time now);
	static bool Prune(RecordingRecord& recording, Time now);
	static JobRecord& RequireJob(State& state, std::string_view token);
	static std::size_t CountJobs(const State& state, std::string_view recording);
	static void ValidateJob(State& state, JobRecord& job, const std::optional<std::string>& defaultReceiverUri);
	static std::shared_ptr<const Source> FindSource(const State& state, const JobSource& source,
													std::string_view type = {}, std::string_view tag = {});
	static bool AssignReceiverTracks(State& state, std::string_view receiver);
	static const JobRecord* Winner(const State& state, std::string_view recording, std::string_view track);
	static JobState JobStatus(const State& state, const JobRecord& job);
	static bool UpdateTransfers(State& state, RecordingRecord& recording, Time now);
	static Entry Project(const State& state, const RecordingRecord& recording, const JobRecord* job);
	const JobRecord* ChannelJob(const RecordingRecord& recording) const;
	static void Close(RecordingRecord& recording, Time now);
	static void Open(State& state, RecordingRecord& recording, Time now, Steady::time_point steady,
					 std::mt19937_64& random);
	static void Schedule(RecordingRecord& recording, Time now, Steady::time_point steady, bool window,
						 std::chrono::seconds minimum, std::chrono::seconds maximum, std::mt19937_64& random);
	void Advance(Steady::time_point steady);
	static void ChangeMode(State& state, JobRecord& job, bool active, Time now);
	static RecordingRecord& Bind(State& state, Source source);
	static void AttachChannelJob(State& state, RecordingRecord& recording, std::string token);

	const std::string path_;
	const Clock clock_;
	const SteadyClock monotonic_;
	const PhaseError phaseError_;
	const std::size_t standaloneCapacity_;
	std::mutex mutex_;
	std::condition_variable_any phaseChanged_;
	std::size_t revision_ = 0;
	Steady::time_point retryAt_ = Steady::time_point::min();
	State state_;
	Observer observer_;
	std::mt19937_64 random_;
};
std::string RecordingUtc(RecordingArchive::Time time);
std::vector<std::string> RecordingTracks(const RecordingArchive::Source& source);
RecordingArchive::Tree RecordingSourceXml(const RecordingArchive::Source& source);
RecordingArchive::Tree RecordingSourceXml(const RecordingArchive::Configuration& source);
const char* RecordingTransferName(RecordingArchive::Transfer state);
} // namespace osrv
