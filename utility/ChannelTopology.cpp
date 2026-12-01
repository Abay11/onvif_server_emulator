#include "ChannelTopology.h"
#include "ConfigValidation.h"
#include "ForwardAudio.h"
#include "MediaProfilesManager.h"

#include <boost/property_tree/json_parser.hpp>
#include <openssl/sha.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <span>
#include <sstream>
#include <unistd.h>

namespace utility::media
{
namespace
{
using Tree = boost::property_tree::ptree;

[[noreturn]] void Invalid(const std::string& catalog, const std::string& token)
{
	throw std::invalid_argument("Invalid channel topology reference in " + catalog + ": " + token);
}

auto FindToken(auto& list, std::string_view token, const char* field)
{
	return std::ranges::find_if(
			list, [&](const auto& entry) { return entry.second.template get<std::string>(field, "") == token; });
}

Tree& Catalog(Tree& document, const std::string& channel, const std::string& type)
{
	if (channel.empty() && type == "MediaProfiles")
	{
		if (!document.get_child_optional("unassignedProfiles"))
			document.put_child("unassignedProfiles", {});
		return document.get_child("unassignedProfiles");
	}
	auto& channels = document.get_child("channels");
	const auto owner = FindToken(channels, channel, "token");
	if (owner == channels.end())
		throw osrv::configuration_conflict();
	auto& media = owner->second.get_child("media");
	if (!media.get_child_optional(type))
		media.put_child(type, {});
	return media.get_child(type);
}

std::string AudioToken(std::string_view prefix, const std::string& channel)
{
	if (prefix.size() + channel.size() <= 64)
		return std::string(prefix) + channel;
	unsigned char digest[SHA256_DIGEST_LENGTH];
	SHA256(reinterpret_cast<const unsigned char*>(channel.data()), channel.size(), digest);
	std::string result(prefix);
	// A dot separates hashed identities from the channel token alphabet.
	result += '.';
	for (unsigned char value : std::span(digest).first<20>())
	{
		const char* hex = "0123456789abcdef";
		result += hex[value >> 4];
		result += hex[value & 15];
	}
	return result;
}

void CompleteAudioCatalog(Tree& channels, std::set<std::string>& generated)
{
	std::set<std::string> tokens;
	const Tree empty;
	for (const auto& [_, channel] : channels)
		for (const auto& [unused, encoder] : channel.get_child("media.AudioEncoder", empty))
			tokens.insert(encoder.get<std::string>("token"));

	for (auto& [_, channel] : channels)
	{
		auto& catalog = channel.get_child("media");
		if (catalog.get_child("AudioSources", empty).empty())
		{
			if (!catalog.get_child("AudioEncoder", empty).empty())
				Invalid("AudioEncoder", channel.get<std::string>("token"));
			continue;
		}
		if (!catalog.get_child_optional("AudioEncoder"))
			catalog.put_child("AudioEncoder", {});
		auto& encoders = catalog.get_child("AudioEncoder");
		std::set<std::string_view> variants;
		for (auto& [unused, encoder] : encoders)
		{
			const auto& format = ResolveAudioFormat(encoder);
			encoder.put("Encoding", std::string(format.media2Encoding));
			encoder.put("WireVariant", std::string(format.variant));
			variants.insert(format.variant);
		}
		for (const auto& format : StandardForwardAudioFormats)
		{
			if ((format.media2Encoding == "G726" && format.bitrate != 32) ||
					!variants.insert(format.variant).second)
				continue;
			const auto prefix = "AudioEnc_" + std::string(format.variant) + "_";
			const auto channelToken = channel.get<std::string>("token");
			auto token = AudioToken(prefix, channelToken);
			for (unsigned suffix = 1; !tokens.insert(token).second; ++suffix)
				token = AudioToken(prefix, channelToken + "." + std::to_string(suffix));
			generated.insert(token);
			Tree encoder;
			encoder.put("token", token);
			encoder.put("Name", std::string(format.name));
			encoder.put("UseCount", 0);
			encoder.put("Encoding", std::string(format.media2Encoding));
			encoder.put("WireVariant", std::string(format.variant));
			encoder.put("Bitrate", format.bitrate);
			encoder.put("SampleRate", format.sampleRate);
			encoders.push_back({"", std::move(encoder)});
		}
	}
}


void ValidateAudioOutput(const Tree& channel, const std::string& channelToken)
{
	const auto& catalog = channel.get_child("media");
	const auto mode = channel.get<std::string>("audioOutput.mode", "");
	const Tree empty;
	if (mode == "disabled")
	{
		if (!catalog.get_child("AudioOutput", empty).empty() || !catalog.get_child("AudioDecoder", empty).empty())
			Invalid("audioOutput.mode", channelToken);
		return;
	}
	if (mode != "speaker" && mode != "file")
		Invalid("audioOutput.mode", channelToken);
	if (mode == "file")
	{
		const auto format = channel.get<std::string>("audioOutput.format", "");
		if (format != "raw" && format != "wav" && format != "mp3")
			Invalid("audioOutput.format", channelToken);
		const auto directory = channel.get<std::string>("audioOutput.directory", "");
		if (!std::filesystem::path(directory).is_absolute() || directory.find('\0') != std::string::npos)
			Invalid("audioOutput.directory", channelToken);
	}
	for (const auto* type : {"AudioOutput", "AudioDecoder"})
	{
		const auto list = catalog.get_child_optional(type);
		if (!list || list->size() != 1)
			Invalid(type, channelToken);
	}
	const auto& output = catalog.get_child("AudioOutput").front().second;
	const auto level = output.get<int>("OutputLevel");
	if (level < ChannelTopology::AudioOutputLevelMin || level > ChannelTopology::AudioOutputLevelMax)
		Invalid("AudioOutput.OutputLevel", channelToken);
}

} // namespace

Tree ChannelTopology::DefaultAudioConfiguration(std::string_view type, const std::string& channel)
{
	const bool output = type == "AudioOutput";
	Tree config;
	config.put("token", AudioToken(std::string(type) + "Config_", channel));
	config.put("Name", output ? "Audio output" : "Audio decoder");
	if (output)
	{
		config.put("OutputToken", AudioToken("AudioOutput_", channel));
		config.put("OutputLevel", AudioOutputLevelMax);
	}
	return config;
}

ChannelTopology::ChannelTopology(const Tree& document) : channels_(document.get_child("channels"))
{
	if (channels_.empty() || channels_.size() > 32)
		throw std::invalid_argument("Channel count must be between 1 and 32");

	CompleteAudioCatalog(channels_, generated_audio_encoders_);
	for (auto& [_, channel] : channels_)
	{
		const auto channelToken = channel.get<std::string>("token");
		auto index = [&](const std::string& catalog, const std::string& token) {
			if (token.empty() || !owners_[catalog].emplace(token, channelToken).second)
				Invalid(catalog, token);
		};

		index("channels", channelToken);
		const auto videoSource = channel.get<std::string>("videoSource.token");
		index("VideoSources", videoSource);
		ValidateAudioOutput(channel, channelToken);
		const auto& catalog = channel.get_child("media");
		const Tree empty;
		for (const auto& [unused, output] : catalog.get_child("AudioOutput", empty))
		{
			const auto token = output.get<std::string>("OutputToken");
			index("AudioOutputs", token);
			Tree item;
			item.put("token", token);
			if (!media_.get_child_optional("AudioOutputs"))
				media_.put_child("AudioOutputs", {});
			media_.get_child("AudioOutputs").push_back({"", std::move(item)});
		}
		for (const auto& [type, items] : catalog)
		{
			if (!media_.get_child_optional(type))
				media_.put_child(type, {});
			for (const auto& [unused, item] : items)
			{
				const auto token = item.get_optional<std::string>(type == "AudioSources" ? "Token" : "token");
				if (token)
					index(type, *token);
				auto& projected = media_.get_child(type).push_back({"", item})->second;
				if (type == "MediaProfiles")
					projected.put("channel", channelToken);
			}
		}

		for (const auto& [unused, config] : catalog.get_child("PTZ"))
		{
			const auto node = config.get<std::string>("NodeToken");
			const auto owner = Owner("PTZNodes", node);
			if (owner.empty())
				index("PTZNodes", node);
			else if (owner != channelToken)
				Invalid("PTZ.NodeToken", node);
		}
		for (const auto& [unused, source] : catalog.get_child("VideoSource"))
		{
			if (source.get<std::string>("SourceToken") != videoSource)
				Invalid("VideoSource.SourceToken", source.get<std::string>("SourceToken"));
			for (const auto& [entryKey, item] : source.get_child("CompatiblePtzNodes", empty))
				if (Owner("PTZNodes", item.data()) != channelToken)
					Invalid("CompatiblePtzNodes", item.data());
			for (const auto& [entryKey, item] : source.get_child("CompatibleAnalyticsConfigurations", empty))
				if (Owner("Analytics", item.data()) != channelToken)
					Invalid("CompatibleAnalyticsConfigurations", item.data());
		}
		for (const auto& [unused, source] : catalog.get_child("AudioSource"))
		{
			const auto token = source.get<std::string>("SourceToken");
			if (Owner("AudioSources", token) != channelToken)
				Invalid("AudioSource.SourceToken", token);
		}
		for (const auto& [unused, profile] : catalog.get_child("MediaProfiles"))
		{
			for (const auto& type : osrv::CONFIGURATION_ENUMERATION)
			{
				const auto token = profile.get<std::string>(type, "");
				if (!token.empty() && Owner(type, token) != channelToken)
					Invalid(type, token);
			}
			if (auto owner = profile.get_optional<std::string>("channel"); owner && *owner != channelToken)
				Invalid("MediaProfiles.channel", *owner);
		}
		for (const auto& [unused, encoder] : catalog.get_child("VideoEncoder"))
		{
			const auto token = encoder.get<std::string>("token");
			const auto& legacy = catalog.get_child("VideoEncoderConfigurations");
			const auto match = FindToken(legacy, token, "token");
			if (match == legacy.end())
				Invalid("VideoEncoderConfigurations", token);
			const auto width = encoder.get<int>("Resolution.Width");
			const auto height = encoder.get<int>("Resolution.Height");
			const auto rate = encoder.get<double>("RateControl.FrameRateLimit");
			const auto bitrate = encoder.get<int>("RateControl.BitrateLimit");
			const auto gop = encoder.get<int>("GovLength");
			const auto quality = encoder.get<double>("Quality");
			const auto profile = encoder.get<std::string>("Profile");
			if (encoder.get<std::string>("Encoding") != "H264" ||
					(profile != "Baseline" && profile != "Main" && profile != "High") || width < 16 || height < 16 ||
					width > 4096 || height > 4096 || width % 2 || height % 2 || rate < 1 || rate > 120 ||
					std::floor(rate) != rate || bitrate < 1 || bitrate > 2048000 || gop < 1 || gop > 250 || quality < 0 ||
					quality > 10)
				Invalid("H264 settings", token);
			const auto& other = match->second;
			for (const auto* field : {"Name", "Encoding", "Resolution.Width", "Resolution.Height", "GuaranteedFrameRate"})
				if (encoder.get<std::string>(field, "") != other.get<std::string>(field, ""))
					Invalid("VideoEncoderConfigurations", token);
			for (const auto* field : {"RateControl.FrameRateLimit", "RateControl.BitrateLimit", "Quality"})
				if (encoder.get<double>(field, 0) != other.get<double>(field, 0))
					Invalid("VideoEncoderConfigurations", token);
			if (encoder.get<std::string>("Profile") != other.get<std::string>("H264.H264Profile") ||
					encoder.get<int>("GovLength") != other.get<int>("H264.GovLength") ||
					other.get<int>("RateControl.EncodingInterval") != 1)
				Invalid("H264", token);
		}
		for (const auto& [unused, encoder] : catalog.get_child("VideoEncoderConfigurations"))
		{
			const auto token = encoder.get<std::string>("token");
			if (Owner("VideoEncoder", token) != channelToken)
				Invalid("VideoEncoder", token);
		}
	}
	for (const auto* type : {"Analytics", "Metadata", "AudioOutputs", "AudioOutput", "AudioDecoder"})
		if (!media_.get_child_optional(type))
			media_.put_child(type, {});
	if (const auto unassigned = document.get_child_optional("unassignedProfiles"))
		for (const auto& [_, profile] : *unassigned)
		{
			const auto token = profile.get<std::string>("token");
			if (profile.get_optional<std::string>("channel") || profile.get<bool>("fixed") || token.empty() ||
					!owners_["MediaProfiles"].emplace(token, "").second)
				Invalid("unassignedProfiles", token);
			for (const auto& type : osrv::CONFIGURATION_ENUMERATION)
				if (!profile.get<std::string>(type, "").empty())
					Invalid("unassignedProfiles", token);
			media_.get_child("MediaProfiles").push_back({"", profile});
		}
}

ChannelTopology ChannelTopology::Load(const std::string& path)
{
	std::ifstream stream(path);
	if (!stream)
		throw std::runtime_error("Cannot open channel topology: " + path);
	const std::string bytes(std::istreambuf_iterator<char>(stream), {});
	utility::ValidateConfig("channels.config", bytes);
	std::istringstream input(bytes);
	Tree document;
	boost::property_tree::read_json(input, document);
	ChannelTopology topology(document);
	topology.ValidateAudioOutputDirectories();
	return topology;
}

void ChannelTopology::ValidateAudioOutputDirectories() const
{
	for (const auto& [_, channel] : channels_)
	{
		if (channel.get<std::string>("audioOutput.mode") != "file")
			continue;
		const auto directory = channel.get<std::string>("audioOutput.directory");
		std::error_code error;
		if (!std::filesystem::is_directory(directory, error) || access(directory.c_str(), W_OK | X_OK) != 0)
			throw std::invalid_argument("Audio output directory is unavailable for channel " +
																			channel.get<std::string>("token") + ": " + directory);
	}
}

void ChannelTopology::SaveMedia(const std::string& path, const Tree& previous, const Tree& next) const
{
	ConfigsReaderWriter writer(path);
	writer.Read();
	auto& document = writer.ConfigsTree();
	const ChannelTopology storedTopology(document);
	std::set<std::string> materialized;

	const auto ensureAudioAttachment = [&](const Tree& profile, const Tree* old, const std::string& owner) {
		for (const auto* type : {"AudioSource", "AudioEncoder"})
		{
			const auto token = profile.get<std::string>(type, "");
			if (token.empty() || (old && token == old->get<std::string>(type, "")))
				continue;
			if (storedTopology.Owner(type, token) != owner)
				throw osrv::configuration_conflict();
			if (std::string_view(type) != "AudioEncoder")
				continue;
			const auto& saved = storedTopology.Media().get_child(type);
			const auto savedEncoder = FindToken(saved, token, "token");
			const auto& active = next.get_child(type);
			const auto activeEncoder = FindToken(active, token, "token");
			if (activeEncoder == active.end() || ResolveAudioFormat(savedEncoder->second).variant !=
																						 ResolveAudioFormat(activeEncoder->second).variant)
				throw osrv::configuration_conflict();
			auto& encoders = Catalog(document, owner, type);
			if (FindToken(encoders, token, "token") == encoders.end())
			{
				if (!generated_audio_encoders_.contains(token))
					throw osrv::configuration_conflict();
				encoders.push_back({"", savedEncoder->second});
				materialized.insert(token);
			}
		}
	};

	std::set<std::string> types;
	for (const auto* media : {&previous, &next})
		for (const auto& [type, _] : *media)
			types.insert(type);

	const Tree empty;
	for (const auto& type : types)
	{
		const auto& before = previous.get_child(type, empty);
		const auto& after = next.get_child(type, empty);
		if (before == after)
			continue;
		if (type == "AudioOutputs")
			throw osrv::configuration_conflict();
		const auto* field = type == "AudioSources" ? "Token" : "token";
		std::set<std::string> tokens;
		for (const auto* list : {&before, &after})
			for (const auto& [_, item] : *list)
			{
				const auto token = item.get_optional<std::string>(field);
				if (!token)
					throw osrv::configuration_conflict();
				tokens.insert(*token);
			}
		for (const auto& token : tokens)
		{
			const auto old = FindToken(before, token, field);
			const auto update = FindToken(after, token, field);
			const bool existed = old != before.end(), exists = update != after.end();
			if (existed && exists && old->second == update->second)
				continue;
			const std::string oldOwner = type != "MediaProfiles" ? std::string(Owner(type, token))
																	 : existed							 ? old->second.get<std::string>("channel", "")
																													 : "";
			const std::string newOwner =
					type == "MediaProfiles" && exists ? update->second.get<std::string>("channel", "") : oldOwner;
			if (!oldOwner.empty() && newOwner != oldOwner)
				throw osrv::configuration_conflict();

			if (type == "MediaProfiles" && exists)
				ensureAudioAttachment(update->second, existed ? &old->second : nullptr, newOwner);
			if (existed && exists && (type == "AudioEncoder" || type == "AudioSource" || type == "MediaProfiles"))
			{
				auto& catalog = Catalog(document, oldOwner, type);
				auto stored = FindToken(catalog, token, field);
				const auto& expected = old->second;
				const auto& replacement = update->second;
				if (type != "MediaProfiles" && storedTopology.Owner(type, token) != oldOwner)
					throw osrv::configuration_conflict();

				if (type == "AudioEncoder")
				{
					const auto& projected = storedTopology.Media().get_child(type);
					const auto normalized = FindToken(projected, token, field);
					if (normalized == projected.end() ||
							ResolveAudioFormat(normalized->second).variant != ResolveAudioFormat(expected).variant)
						throw osrv::configuration_conflict();
					if (stored == catalog.end())
					{
						if (!generated_audio_encoders_.contains(token))
							throw osrv::configuration_conflict();
						stored = catalog.push_back({"", normalized->second});
						materialized.insert(token);
					}
				}

				bool audioOnly = oldOwner == newOwner;
				if (type == "MediaProfiles")
				{
					auto beforeProfile = expected;
					auto afterProfile = replacement;
					for (const auto* key : {"AudioSource", "AudioEncoder"})
					{
						beforeProfile.erase(key);
						afterProfile.erase(key);
					}
					audioOnly = audioOnly && beforeProfile == afterProfile;
				}
				if (audioOnly)
				{
					if (stored == catalog.end())
						throw osrv::configuration_conflict();
					const auto merge = [&](const char* key) {
						const auto oldValue = expected.get_optional<std::string>(key);
						const auto newValue = replacement.get_optional<std::string>(key);
						if (oldValue == newValue)
							return;
						const auto savedValue = stored->second.get_optional<std::string>(key);
						if (savedValue != oldValue && savedValue != newValue)
							throw osrv::configuration_conflict();
						if (newValue)
							stored->second.put(key, *newValue);
						else
							stored->second.erase(key);
					};
					if (type == "MediaProfiles")
					{
						merge("AudioSource");
						merge("AudioEncoder");
					}
					else
					{
						merge("Name");
						merge(type == "AudioEncoder" ? "Bitrate" : "SourceToken");
						if (type == "AudioEncoder")
						{
							merge("SampleRate");
							stored->second.put("WireVariant", replacement.get<std::string>("WireVariant"));
							stored->second.put("Encoding", replacement.get<std::string>("Encoding"));
						}
					}
					continue;
				}
			}
			if (existed)
			{
				auto& catalog = Catalog(document, oldOwner, type);
				const auto stored = FindToken(catalog, token, field);
				auto expected = old->second;
				expected.erase("channel");
				if (stored == catalog.end() || stored->second != expected)
					throw osrv::configuration_conflict();
				if (exists && oldOwner == newOwner)
				{
					stored->second = update->second;
					stored->second.erase("channel");
					continue;
				}
				catalog.erase(stored);
			}
			if (exists)
			{
				auto& catalog = Catalog(document, newOwner, type);
				if (FindToken(catalog, token, field) != catalog.end())
					throw osrv::configuration_conflict();
				auto value = update->second;
				value.erase("channel");
				catalog.push_back({"", value});
			}
		}
	}
	const ChannelTopology updatedTopology(document);
	for (const auto* type : {"AudioOutput", "AudioDecoder"})
		if (previous.get_child(type, empty) != next.get_child(type, empty) &&
				updatedTopology.Media().get_child(type) != next.get_child(type))
			throw osrv::configuration_conflict();
	if (updatedTopology.Media().get_child("AudioOutputs") != storedTopology.Media().get_child("AudioOutputs"))
		throw osrv::configuration_conflict();
	writer.BeforeSave([](const std::string& bytes) { utility::ValidateConfig("channels.config", bytes); });
	writer.SaveJson(ChannelConfigJson(document));
	for (const auto& token : materialized)
		generated_audio_encoders_.erase(token);
}

std::string_view ChannelTopology::Owner(std::string_view catalog, std::string_view token) const
{
	const auto group = owners_.find(catalog);
	if (group == owners_.end())
		return {};
	const auto entry = group->second.find(token);
	return entry == group->second.end() ? std::string_view{} : std::string_view(entry->second);
}
} // namespace utility::media
