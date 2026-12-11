#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace osrv::event
{
class EventSource;
}

namespace osrv::device_io
{
struct Input
{
	std::string token;
	bool initial = false;
	bool automatic = true;
	bool idleClosed = false;
};

inline constexpr std::chrono::milliseconds MinRelayDelay{1};
inline constexpr std::chrono::milliseconds MaxRelayDelay{120000};

enum class RelayMode
{
	Bistable,
	Monostable
};

struct RelaySettings
{
	RelayMode mode = RelayMode::Bistable;
	std::chrono::milliseconds delay{1000};
	bool idleClosed = false;
	bool operator==(const RelaySettings&) const = default;
};

struct Relay
{
	std::string token;
	RelaySettings settings;
	std::vector<std::string> inputs;
};

struct Simulation
{
	bool enabled = true;
	bool automatic = true;
	std::chrono::seconds interval{30};
};

using Wiring = std::map<std::string, std::vector<std::string>>;
using RelaySettingsByToken = std::map<std::string, RelaySettings>;
using InputIdleStatesByToken = std::map<std::string, std::optional<bool>>;

struct Configuration
{
	std::uint64_t revision = 0;
	std::size_t pendingInputs = 0;
	std::size_t pendingRelays = 0;
	Simulation simulation;
	std::vector<Input> inputs;
	std::vector<Relay> relays;
};

struct InputState
{
	std::string token;
	bool active;
	bool idleClosed = false;
};

struct RelayState
{
	std::string token;
	bool active;
	bool closed;
};

struct Snapshot
{
	std::vector<InputState> inputs;
	std::vector<RelayState> relays;
};

struct UnknownRelay : std::invalid_argument
{
	UnknownRelay() : std::invalid_argument("Unknown Relay Output token")
	{
	}
};

struct UnknownDigitalInput : std::invalid_argument
{
	UnknownDigitalInput() : std::invalid_argument("Unknown Digital Input token")
	{
	}
};

struct Conflict : std::runtime_error
{
	Conflict() : std::runtime_error("Device I/O configuration changed")
	{
	}
};

class Controller : public std::enable_shared_from_this<Controller>
{
public:
	static constexpr std::size_t MaxPorts = 1024;
	using Clock = std::chrono::steady_clock;
	using Time = Clock::time_point;
	using OnChange = std::function<void(const Snapshot&, const Snapshot&)>;

	explicit Controller(const std::filesystem::path& directory, Time now = Clock::now());
	~Controller();
	void Start(const std::shared_ptr<event::EventSource>& executor, OnChange onChange = {});
	void Shutdown();
	std::shared_ptr<const Snapshot> GetSnapshot() const;
	void SetInputIdleStates(const InputIdleStatesByToken& settings, Time now = Clock::now());
	void SetRelaySettings(std::string_view token, RelaySettings settings, Time now = Clock::now());
	void SetRelayState(std::string_view token, bool active, Time now = Clock::now());
	bool RunOnce(std::string_view token, Time now = Clock::now());
	void Advance(Time now);

	Configuration GetConfiguration() const;
	Configuration Save(std::uint64_t revision, std::size_t inputs, std::size_t relays, const Simulation& simulation,
										 const Wiring& wiring, Time now = Clock::now(), const RelaySettingsByToken& settings = {});

private:
	struct InputRuntime
	{
		bool baseline;
		std::optional<Time> automatic;
		std::optional<Time> pulse;
	};
	struct RelayRuntime
	{
		bool active = false;
		std::optional<Time> expiry;
	};
	struct Timer;
	template <typename Function> auto Invoke(Function function) -> std::invoke_result_t<Function>;
	void Load(const std::filesystem::path& directory);
	void Refresh(Time now);
	void AdvanceLocked(Time now);
	void Schedule();
	std::size_t RelayIndex(std::string_view token) const;
	void Persist(const Configuration& candidate) const;
	void Commit(Configuration candidate, Time now);

	const std::filesystem::path path_;
	mutable std::mutex mutex_;
	Configuration config_;
	std::uint64_t nextToken_ = 0;
	std::vector<InputRuntime> inputs_;
	std::vector<RelayRuntime> relays_;
	std::atomic<std::shared_ptr<const Snapshot>> snapshot_;
	std::weak_ptr<event::EventSource> executor_;
	std::unique_ptr<Timer> timer_;
	OnChange onChange_;
	bool stopped_ = false;
};
} // namespace osrv::device_io
