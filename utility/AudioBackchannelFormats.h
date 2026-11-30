#pragma once

#include <array>

namespace utility::media
{
struct BackchannelFormat
{
	int payload;
	const char* encoding;
	int bitrate;
	int g726Bits;
	const char* depayloader;
	const char* decoder;
};

inline constexpr int BackchannelClockRate = 8000;
inline constexpr std::array BackchannelFormats{BackchannelFormat{0, "PCMU", 64, 0, "rtppcmudepay", "mulawdec"},
																							 BackchannelFormat{8, "PCMA", 64, 0, "rtppcmadepay", "alawdec"},
																							 BackchannelFormat{98, "G726-16", 16, 2, nullptr, "avdec_g726"},
																							 BackchannelFormat{99, "G726-24", 24, 3, nullptr, "avdec_g726"},
																							 BackchannelFormat{100, "G726-32", 32, 4, nullptr, "avdec_g726"},
																							 BackchannelFormat{101, "G726-40", 40, 5, nullptr, "avdec_g726"}};
} // namespace utility::media
