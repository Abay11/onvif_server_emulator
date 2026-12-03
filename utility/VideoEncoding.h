#pragma once

#include <boost/property_tree/ptree.hpp>

#include <cmath>
#include <stdexcept>
#include <string>

namespace utility::media
{

inline constexpr const char* VideoEncoding = "JPEG";
inline constexpr int MaxRtpJpegDimension = 2040;
inline constexpr int MaxJpegFrameRate = 120;

struct JpegSettings
{
	int width;
	int height;
	int frameRate;
	double quality;

	bool operator==(const JpegSettings&) const = default;
};

inline bool IsRtpJpegDimension(int size)
{
	return size >= 8 && size <= MaxRtpJpegDimension && size % 8 == 0;
}

inline bool IsJpegFrameRate(double rate)
{
	return rate >= 1 && rate <= MaxJpegFrameRate && std::floor(rate) == rate;
}

inline bool IsJpegQuality(double quality)
{
	return quality >= 0 && quality <= 10;
}

inline JpegSettings ReadJpegSettings(const boost::property_tree::ptree& config)
{
	const auto width = config.get<double>("Resolution.Width");
	const auto height = config.get<double>("Resolution.Height");
	const auto rate = config.get<double>("RateControl.FrameRateLimit");
	const auto quality = config.get<double>("Quality");
	const auto validDimension = [](double size) {
		return size >= 8 && size <= MaxRtpJpegDimension && std::floor(size) == size &&
				IsRtpJpegDimension(static_cast<int>(size));
	};
	const auto token = config.get<std::string>("token", "(unknown token)");
	if (config.get<std::string>("Encoding") != VideoEncoding)
		throw std::invalid_argument("Video encoder " + token + " must use JPEG");
	if (!validDimension(width) || !validDimension(height))
		throw std::invalid_argument("Video encoder " + token + " requires dimensions that are multiples of 8 from 8 to 2040");
	if (!IsJpegFrameRate(rate) || !IsJpegQuality(quality))
		throw std::invalid_argument("Video encoder " + token + " requires 1–120 fps and JPEG quality from 0 to 10");
	return {static_cast<int>(width), static_cast<int>(height), static_cast<int>(rate), quality};
}

inline int JpegQuality(double quality)
{
	return static_cast<int>(std::lround(quality * 10));
}

} // namespace utility::media
