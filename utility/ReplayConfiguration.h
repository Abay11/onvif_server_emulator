#pragma once

#include <string_view>

namespace osrv::replay
{
inline constexpr unsigned DefaultSessionTimeout = 60;
inline constexpr unsigned MinSessionTimeout = 10;
inline constexpr unsigned MaxSessionTimeout = 3600;

enum class DurationStatus { Valid, Malformed, Unsupported };
struct SessionDuration
{
	DurationStatus status;
	unsigned seconds = 0;
};

SessionDuration ParseSessionTimeout(std::string_view duration);
} // namespace osrv::replay
