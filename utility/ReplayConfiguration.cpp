#include "ReplayConfiguration.h"

#include <algorithm>
#include <array>

namespace osrv::replay
{
SessionDuration ParseSessionTimeout(std::string_view duration)
{
	constexpr auto whitespace = " \t\r\n";
	const auto first = duration.find_first_not_of(whitespace);
	if (first == std::string_view::npos)
		return {DurationStatus::Malformed};
	duration = duration.substr(first, duration.find_last_not_of(whitespace) - first + 1);

	bool unsupported = duration.starts_with('-');
	if (unsupported)
		duration.remove_prefix(1);
	if (!duration.starts_with('P'))
		return {DurationStatus::Malformed};
	duration.remove_prefix(1);

	constexpr std::array<unsigned, 6> secondsPerUnit{0, 0, 86400, 3600, 60, 1};
	unsigned seconds = 0;
	bool time = false;
	size_t nextUnit = 0;
	while (!duration.empty())
	{
		if (!time && duration.starts_with('T'))
		{
			duration.remove_prefix(1);
			time = true;
			nextUnit = 3;
		}

		const auto integerEnd = duration.find_first_not_of("0123456789");
		if (integerEnd == 0 || integerEnd == std::string_view::npos)
			return {DurationStatus::Malformed};
		unsigned count = 0;
		// Cap intermediate values while continuing to validate the lexical form.
		for (char digit : duration.substr(0, integerEnd))
			count = std::min(MaxSessionTimeout + 1, count * 10 + (digit - '0'));
		duration.remove_prefix(integerEnd);

		if (duration.starts_with('.'))
		{
			duration.remove_prefix(1);
			const auto fractionEnd = duration.find_first_not_of("0123456789");
			if (!time || fractionEnd == 0 || fractionEnd == std::string_view::npos || duration[fractionEnd] != 'S')
				return {DurationStatus::Malformed};
			unsupported |= duration.substr(0, fractionEnd).find_first_not_of('0') != std::string_view::npos;
			duration.remove_prefix(fractionEnd);
		}

		const std::string_view units = time ? "HMS" : "YMD";
		const auto unit = units.find(duration.front());
		if (unit == std::string_view::npos)
			return {DurationStatus::Malformed};
		const auto index = unit + (time ? 3 : 0);
		if (index < nextUnit)
			return {DurationStatus::Malformed};
		nextUnit = index + 1;
		duration.remove_prefix(1);

		if (secondsPerUnit[index] == 0)
			unsupported |= count != 0;
		else
			seconds = std::min(MaxSessionTimeout + 1, seconds + count * secondsPerUnit[index]);
	}

	if (nextUnit == 0)
		return {DurationStatus::Malformed};
	if (unsupported || seconds < MinSessionTimeout || seconds > MaxSessionTimeout)
		return {DurationStatus::Unsupported};
	return {DurationStatus::Valid, seconds};
}
} // namespace osrv::replay
