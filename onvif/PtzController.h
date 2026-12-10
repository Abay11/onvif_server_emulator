#pragma once

#include "../utility/PtzInventory.h"
#include "Notification.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace osrv::ptz
{
using AxisValues = std::array<std::optional<double>, 3>;

enum class Motion
{
	Absolute,
	Relative,
	Continuous
};
struct Move
{
	Motion kind;
	AxisValues values;
	Coordinates speed;
	Limits limits;
	double timeout = 0;
};

struct Preset
{
	std::string name;
	Coordinates position;
};

class ControlFault : public std::runtime_error
{
public:
	ControlFault(std::string detail, const char* message, bool receiver = false,
							 std::string subcode = "ter:InvalidArgVal")
			: std::runtime_error(message), detail(std::move(detail)), receiver(receiver), subcode(std::move(subcode))
	{
	}
	std::string detail;
	bool receiver;
	std::string subcode;
};

class DefinitionConflict : public ControlFault
{
public:
	DefinitionConflict() : ControlFault("ter:ConfigurationConflict", "The definition changed. Reload it before editing.")
	{
	}
};

class SaveFault : public ControlFault
{
public:
	SaveFault(const char* detail, const char* message) : ControlFault(detail, message, true, "ter:Action")
	{
	}
};

inline constexpr int MaxTourSpots = 64;
inline constexpr int MaxTourRepeats = 10000;
inline constexpr double MaxTourDuration = 86400;
inline constexpr double MaxSpotStay = 3600;

struct TourSpot
{
	std::optional<std::string> preset;
	bool home = false;
	AxisValues position;
	AxisValues speed;
	std::optional<double> stay;
};

struct Tour
{
	std::string token;
	std::string profile;
	std::string name;
	bool automatic = false;
	bool backward = false;
	std::optional<int> repeats;
	std::optional<double> duration;
	std::vector<TourSpot> spots;
};

struct TourStatus
{
	Tour definition;
	std::string_view state;
	std::optional<std::size_t> current;
};

struct PresetRecall
{
	std::string token;
	std::string name;
	std::string profile;
	std::uint64_t sequence = 0;
	std::string_view outcome;
};

struct Snapshot
{
	Coordinates position;
	std::array<bool, 3> moving;
	std::chrono::system_clock::time_point utc;
	std::map<std::string, std::string> accessories;
	std::string auxiliaryCommand;
	std::string preset;
	PresetRecall recall;
	bool washing = false;
	std::string tour;
	std::string tourProfile;
	std::optional<std::size_t> tourSpot;
	std::string_view tourState = "Idle";
	std::string_view tourPhase = "Idle";
	std::array<std::optional<Motion>, 3> motion;
	bool PanTiltMoving() const
	{
		return moving[0] || moving[1];
	}
	bool ZoomMoving() const
	{
		return moving[2];
	}
};

class Controller
{
public:
	using Clock = std::chrono::steady_clock;
	using Time = Clock::time_point;
	using Now = std::function<Time()>;

	explicit Controller(const Tree& nodes, Now clock = Clock::now, bool schedule = true, std::string statePath = {},
											std::function<void(const std::string&)> log = {},
											std::optional<std::map<std::string, Route>> startupRoutes = {},
											const Tree* initial = nullptr);
	~Controller();

	Snapshot Read(const std::string& token);
	void Command(const std::string& token, const Move& move);
	void Stop(const std::string& token, bool panTilt, bool zoom);
	void Shutdown();
	void Checkpoint();
	std::map<std::string, Preset> Presets(const std::string& token);
	std::string SetPreset(const std::string& token, const std::optional<std::string>& preset,
												const std::optional<std::string>& name, std::string_view expected = {});
	void RemovePreset(const std::string& token, const std::string& preset, std::string_view expected = {});
	void Recall(const std::string& token, const std::optional<std::string>& preset, Move move,
							const std::string& profile = {});
	bool HasHome(const std::string& token);
	void SetHome(const std::string& token);
	std::string Auxiliary(const std::string& node, const std::string& command, const std::string& profile = {});
	using EventSink = std::function<void(event::NotificationMessage)>;
	void Observe(EventSink sink);
	std::vector<event::NotificationMessage> Properties();
	void CheckConfiguration(const std::string& token, const Limits& limits);
	void Routes(std::map<std::string, Route> routes);
	std::vector<TourStatus> Tours(const std::string& node, const std::string& profile);
	TourStatus GetTour(const std::string& node, const std::string& profile, const std::string& token);
	std::string CreateTour(const std::string& node, const std::string& profile);
	std::string CreateTour(const std::string& node, Tour tour);
	void ModifyTour(const std::string& node, Tour tour, std::string_view expected = {});
	static std::string Version(const Preset& preset);
	static std::string Version(const Tour& tour);
	void RemoveTour(const std::string& node, const std::string& profile, const std::string& token,
									std::string_view expected = {});
	void OperateTour(const std::string& node, const std::string& profile, const std::string& token,
									 std::string_view operation, bool resumeOnly = false);

private:
	struct Axis
	{
		double start = 0;
		double target = 0;
		double velocity = 0;
		Time started{};
		double seconds = 0;
		Motion motion = Motion::Absolute;
	};
	struct Execution
	{
		std::string token;
		std::size_t spot = 0;
		int repeats = 0;
		bool paused = false;
		std::optional<Time> dwell;
		Time started;
		Time pausedAt;
		std::array<bool, 3> axes{};
	};
	struct RecallContext
	{
		std::string token;
		std::string name;
		Route route;
		Coordinates target;
	};
	struct Node
	{
		Coordinates position{};
		std::array<Axis, 3> axes;
		Limits physical;
		std::string channel;
		std::string token;
		std::string source;
		std::optional<RecallContext> recalling;
		std::optional<RecallContext> reached;
		PresetRecall recall;
		std::array<bool, 3> reportedMoving{};
		int maxPresets = 0;
		bool homeSupported = false, fixedHome = false;
		std::optional<Coordinates> home;
		std::map<std::string, Preset> presets;
		std::map<std::string, Tour> tours;
		std::optional<Execution> execution;
		int maxTours = 0;
		std::vector<std::string> commands;
		std::map<std::string, std::string> accessories;
		std::string lastAuxiliary;
		std::optional<Time> washingSince;
	};

	void Update(Node& node, Time now);
	void Apply(Node& node, const Move& move, Time now);
	void Save();
	void TryCheckpoint(Time now);
	bool Restore();
	void LoadInitialState(const Tree& initial);
	void InstallRoutes(std::map<std::string, Route> routes, const Tree* initial);
	static bool Moving(const Node& node);
	static TourStatus Status(const Node& node, const Tour& tour);
	static const Tour& FindTour(const Node& node, const std::string& profile, const std::string& token);
	Move ResolveSpot(const Node& node, const Tour& tour, const TourSpot& spot) const;
	void ValidateTour(const Node& node, const Tour& tour) const;
	void BeginTour(Node& node, const Tour& tour, Time now);
	void BeginSpot(Node& node, Time now);
	bool TourOverlaps(const Node& node, const std::array<bool, 3>& axes) const;
	void StopTourAxes(Node& node);
	void AdvanceTour(Node& node, Time now);
	void EndTour(Node& node, bool stopMotion);
	void AutoStart(Node& node, Time now);
	void SaveTours(Node& node, std::map<std::string, Tour> updated);
	void CommitTour(Node& node, const Tour& tour, bool creating);
	static std::string DefinitionVersion(const Tree& definition);
	void Emit(event::NotificationMessage message);
	void ReportMovement(Node& node);
	void ReportRecall(Node& node);
	void CancelRecall(Node& node);
	void PresetEvent(const RecallContext& recall, const char* event);
	void TourEvent(const Node& node, const Tour& tour, const char* operation, bool stateChange);
	event::NotificationMessage MovementMessage(const Node& node, const char* operation) const;
	event::NotificationMessage TourMessage(const Node& node, const Tour& tour, const char* operation,
																				 bool stateChange) const;
	static Tree WriteTourState(const Tour& tour);
	static Tour ReadTourState(const Tree& stored);
	std::map<std::string, Route> routes_;
	void Run();
	std::map<std::string, Node> nodes_;
	Now now_;
	EventSink eventSink_;
	std::string statePath_;
	std::function<void(const std::string&)> log_;
	Time lastCheckpoint_{};
	bool dirty_ = false, settled_ = false;
	std::mutex mutex_;
	std::condition_variable changed_;
	bool stopping_ = false;
	std::thread scheduler_;
};
} // namespace osrv::ptz
