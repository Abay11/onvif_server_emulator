#include <boost/test/unit_test.hpp>

#include "../utility/DateTime.hpp"

#include <chrono>
#include <cstdlib>
#include <optional>

BOOST_AUTO_TEST_CASE(system_utc_datetime_func)
{
	using namespace utility::datetime;

	namespace pt = boost::posix_time;
	auto test_date = "2020-10-27 11:20:42";
	auto actual = posix_datetime_to_utc(pt::time_from_string(test_date));
	std::string expected = "2020-10-27T11:20:42.000000Z";
	BOOST_TEST(expected == actual);

	auto actual2 = posix_time_to_utc(pt::time_from_string(test_date));
	std::string expected2 = "11:20:42.000000Z";
	BOOST_TEST(expected2 == actual2);
}

BOOST_AUTO_TEST_CASE(local_time_formats_apply_the_offset_at_the_displayed_instant)
{
	using namespace std::chrono;
	using utility::datetime::FormatLocalTime;

	struct RestoreTimezone
	{
		std::optional<std::string> value;
		~RestoreTimezone()
		{
			if (value)
				setenv("TZ", value->c_str(), 1);
			else
				unsetenv("TZ");
			tzset();
		}
	};
	const auto* previous = std::getenv("TZ");
	const RestoreTimezone timezone{previous ? std::optional<std::string>(previous) : std::nullopt};
	BOOST_REQUIRE_EQUAL(setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1), 0);
	tzset();

	const auto winter = system_clock::to_time_t(sys_days{year{2020} / January / 1});
	const auto summer = system_clock::to_time_t(sys_days{year{2020} / July / 1});
	BOOST_TEST(FormatLocalTime(winter, "%Y-%m-%d %H:%M:%S") == "2019-12-31 19:00:00");
	BOOST_TEST(FormatLocalTime(summer, "%Y-%m-%d %H:%M:%S") == "2020-06-30 20:00:00");
	BOOST_TEST(FormatLocalTime(winter, "%d/%m/%Y") == "31/12/2019");
	BOOST_TEST(FormatLocalTime(winter, "%I:%M:%S %p") == "07:00:00 PM");
}
