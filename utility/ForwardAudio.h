#pragma once

#include <boost/property_tree/ptree.hpp>

#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

namespace utility::media
{
struct AudioFormat
{
	std::string_view variant, name, legacyEncoding, media2Encoding, rtpEncoding;
	int bitrate, sampleRate, payload;
};

inline constexpr std::array StandardForwardAudioFormats{
	AudioFormat{"PCMU", "G.711 μ-law", "G711", "PCMU", "PCMU", 64, 8, 0},
	AudioFormat{"PCMA", "G.711 A-law", "G711", "PCMA", "PCMA", 64, 8, 8},
	AudioFormat{"G726", "G.726 (RFC 3551)", "G726", "G726", "G726-16", 16, 8, 97},
	AudioFormat{"G726", "G.726 (RFC 3551)", "G726", "G726", "G726-24", 24, 8, 97},
	AudioFormat{"G726", "G.726 (RFC 3551)", "G726", "G726", "G726-32", 32, 8, 97},
	AudioFormat{"G726", "G.726 (RFC 3551)", "G726", "G726", "G726-40", 40, 8, 97},
	AudioFormat{"G726-AAL2", "G.726 (AAL2)", "G726", "G726", "AAL2-G726-16", 16, 8, 97},
	AudioFormat{"G726-AAL2", "G.726 (AAL2)", "G726", "G726", "AAL2-G726-24", 24, 8, 97},
	AudioFormat{"G726-AAL2", "G.726 (AAL2)", "G726", "G726", "AAL2-G726-32", 32, 8, 97},
	AudioFormat{"G726-AAL2", "G.726 (AAL2)", "G726", "G726", "AAL2-G726-40", 40, 8, 97},
};

inline constexpr auto ForwardAudioFormats = [] {
	std::array<AudioFormat, StandardForwardAudioFormats.size() + 25> formats{};
	auto index = 0u;
	for (const auto& format : StandardForwardAudioFormats)
		formats[index++] = format;
	for (const auto rate : {8, 16, 24, 32, 48})
		for (const auto bitrate : {16, 24, 32, 48, 64})
			formats[index++] = {"AAC", "AAC (LATM)", "AAC", "MP4A-LATM", "MP4A-LATM", bitrate, rate, 97};
	return formats;
}();

inline const AudioFormat& ResolveAudioFormat(const boost::property_tree::ptree& encoder)
{
	const auto encoding = encoder.get<std::string>("Encoding");
	const auto alias = encoding == "G711" ? "PCMU" : encoding == "MP4A-LATM" ? "AAC" : encoding;
	const auto variant = encoder.get<std::string>("WireVariant", alias);
	const auto bitrate = encoder.get<int>("Bitrate");
	const auto sampleRate = encoder.get<int>("SampleRate");
	for (const auto& format : ForwardAudioFormats)
		if (variant == format.variant && bitrate == format.bitrate && sampleRate == format.sampleRate &&
				(encoding == format.legacyEncoding || encoding == format.media2Encoding))
			return format;
	throw std::invalid_argument("Unsupported forward audio encoder settings");
}

// FFmpeg emits most-significant-bit-first G.726 codewords. Move whole
// codewords to the least-significant end of each RFC 3551 octet.
inline bool PackG726Rfc3551(unsigned char* bytes, std::size_t size, unsigned bits)
{
	if (bits < 2 || bits > 5 || size * 8 % bits != 0)
		return false;
	unsigned incoming = 0, outgoing = 0, available = 0, pending = 0;
	std::size_t written = 0;
	const unsigned mask = (1u << bits) - 1;
	for (std::size_t offset = 0; offset < size; ++offset)
	{
		incoming = (incoming << 8) | bytes[offset];
		available += 8;
		while (available >= bits)
		{
			available -= bits;
			outgoing |= ((incoming >> available) & mask) << pending;
			pending += bits;
			if (pending >= 8)
			{
				bytes[written++] = static_cast<unsigned char>(outgoing);
				outgoing >>= 8;
				pending -= 8;
			}
		}
	}
	return pending == 0;
}


struct ForwardAudio
{
	std::string source;
	const AudioFormat* format;
	bool operator==(const ForwardAudio&) const = default;
};
} // namespace utility::media
