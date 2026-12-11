#include "../utility/PtzInventory.h"
#include "ConfigurationUi.h"
#include "../Server.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/ChannelTopology.h"
#include "../utility/ConfigValidation.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/MetadataConfiguration.h"
#include <boost/property_tree/json_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <fstream>
#include <set>
#include <sstream>

namespace osrv
{
namespace
{
using Tree = boost::property_tree::ptree;
const Tree Empty;
const std::vector<std::string> Files{
		"common.config", "channels.config", "users.config", "device.config", "device_io.config", "imaging.config", "media.config",
		"media2.config", "ptz.config", "recording_search.config", "recording_control.config", "replay_control.config", "discovery.config",
		"event.config", "io_sources.config", "media_profiles.config", "analytics.config"};
constexpr const char* Secret = "__UNCHANGED_SECRET__";
std::string Json(const Tree& tree)
{
	std::ostringstream output;
	boost::property_tree::write_json(output, tree, false);
	return output.str();
}
Tree Parse(const std::string& bytes)
{
	Tree result;
	std::istringstream input(bytes);
	boost::property_tree::read_json(input, result);
	return result;
}
std::string ReadFile(const std::string& path)
{
	std::ifstream input(path);
	if (!input)
		throw std::runtime_error("Configuration file unavailable");
	return std::string(std::istreambuf_iterator<char>(input), {});
}
std::string ReadDocument(IOnvifServer& server, const std::string& file)
{
	auto& media = *server.MediaProfilesManager();
	if (file == "media_profiles.config" && media.Topology())
		return utility::media::MediaConfigJson(media.ReaderWriter()->ConfigsTree());
	return ReadFile(server.ConfigsPath() + "/" + file);
}
std::string Revision()
{
	return boost::uuids::to_string(boost::uuids::random_generator()());
}
// Replace only password string tokens, preserving all other JSON types and bytes.
std::string PasswordJson(const std::string& bytes, const Tree& accounts, bool redact)
{
	std::vector<std::string> passwords;
	for (const auto& [_, account] : accounts.get_child("users"))
	{
		Tree wrapper;
		wrapper.put("value", redact ? Secret : account.get<std::string>("password"));
		const auto json = Json(wrapper);
		passwords.push_back(json.substr(json.find(':') + 1, json.rfind('}') - json.find(':') - 1));
	}
	auto endString = [&](std::size_t start) {
		for (auto i = start + 1; i < bytes.size(); ++i)
		{
			if (bytes[i] == '\\')
				++i;
			else if (bytes[i] == '"')
				return i + 1;
		}
		throw std::invalid_argument("Invalid JSON string");
	};
	std::string result;
	std::size_t copied = 0, account = 0;
	for (std::size_t i = 0; i < bytes.size();)
	{
		if (bytes[i] != '"')
		{
			++i;
			continue;
		}
		const auto end = endString(i);
		const auto colon = bytes.find_first_not_of(" \r\n\t", end);
		if (colon != std::string::npos && bytes[colon] == ':' &&
				Parse("{\"key\":" + bytes.substr(i, end - i) + "}").get<std::string>("key") == "password")
		{
			const auto start = bytes.find_first_not_of(" \r\n\t", colon + 1);
			if (start == std::string::npos || bytes[start] != '"' || account == passwords.size())
				throw std::invalid_argument("Invalid account password");
			const auto finish = endString(start);
			result += bytes.substr(copied, start - copied) + passwords[account++];
			copied = finish;
			i = finish;
		}
		else
			i = end;
	}
	return result + bytes.substr(copied);
}
void RestorePasswords(Tree& candidate, const Tree& previous)
{
	std::set<std::string> logins;
	for (auto& [_, account] : candidate.get_child("users"))
	{
		const auto login = account.get<std::string>("login");
		if (!logins.insert(login).second)
			throw std::invalid_argument("Duplicate login");
		if (account.get<std::string>("password") != Secret)
			continue;
		const Tree* old = nullptr;
		for (const auto& [__, stored] : previous.get_child("users"))
			if (stored.get<std::string>("login") == login)
				old = &stored;
		if (!old)
			throw std::invalid_argument("A new account needs a password");
		account.put("password", old->get<std::string>("password"));
	}
}
const Tree& Find(const Tree& media, const std::string& type, const std::string& token)
{
	if (auto catalog = media.get_child_optional(type))
		for (const auto& [_, item] : *catalog)
			if (item.get<std::string>("token", "") == token)
				return item;
	throw std::invalid_argument("Unknown " + type + " configuration: " + token);
}
bool Contains(const Tree& list, const std::string& token)
{
	return std::any_of(list.begin(), list.end(), [&](const auto& item) { return item.second.data() == token; });
}
void ValidateMedia(const Tree& media, const Tree& previous, bool metadataEnabled, const std::string& path,
									 const std::string& address)
{
	for (const auto& [type, catalog] : media)
	{
		std::set<std::string> tokens;
		for (const auto& [_, item] : catalog)
			if (auto token = item.get_optional<std::string>("token"))
				if (!tokens.insert(*token).second)
					throw std::invalid_argument("Duplicate " + type + " token");
	}
	for (const auto& [_, old] : previous.get_child("MediaProfiles"))
		if (old.get<bool>("fixed", false))
		{
			const auto& profile = Find(media, "MediaProfiles", old.get<std::string>("token"));
			if (!profile.get<bool>("fixed", false))
				throw std::invalid_argument("A fixed profile cannot become deletable");
		}
	for (const auto& [_, profile] : media.get_child("MediaProfiles"))
	{
		for (const auto& type : CONFIGURATION_ENUMERATION)
			if (type != "All")
				if (const auto token = profile.get<std::string>(type, ""); !token.empty())
					Find(media, type, token);
		const auto metadata = profile.get<std::string>("Metadata", "");
		const auto source = profile.get<std::string>("VideoSource", "");
		if (!metadata.empty() && !metadataEnabled)
			throw std::invalid_argument("Metadata transport is disabled");
		if (!metadata.empty() && source.empty() && profile.get<std::string>("AudioSource", "").empty())
			throw std::invalid_argument("Metadata needs a video or audio source");
		if (!source.empty())
		{
			const auto& video = Find(media, "VideoSource", source);
			const auto analytics = profile.get<std::string>("Analytics", "");
			if (!analytics.empty() && !Contains(video.get_child("CompatibleAnalyticsConfigurations", Tree{}), analytics))
				throw std::invalid_argument("Analytics configuration is incompatible with the video source");
			const auto ptz = profile.get<std::string>("PTZ", "");
			if (!ptz.empty() && !Contains(video.get_child("CompatiblePtzNodes", Tree{}),
																		Find(media, "PTZ", ptz).get<std::string>("NodeToken")))
				throw std::invalid_argument("PTZ configuration is incompatible with the video source");
		}
	}
	for (const auto& [_, item] : media.get_child("Metadata", Empty))
		metadata::Compile(item);
	// Reuse native analytics validation for geometry, bindings and rule limits.
	utility::AnalyticsRules check(media, {}, std::chrono::system_clock::now, utility::lpr::LoadImages(path, address),
																utility::face::LoadImages(path, address));
}
bool OnlyLiveMedia(const Tree& next, const Tree& previous)
{
	auto a = next, b = previous;
	for (const auto* key : {"MediaProfiles", "Metadata"})
	{
		a.erase(key);
		b.erase(key);
	}
	for (auto* tree : {&a, &b})
		for (auto& [_, catalog] : *tree)
			for (auto& [__, config] : catalog)
				config.erase("UseCount");
	return a == b;
}
Tree WithoutLiveAudio(Tree topology)
{
	for (auto& [_, channel] : topology.get_child("channels"))
	{
		auto& media = channel.get_child("media");
		media.erase("AudioEncoder");
		media.erase("AudioSource");
		for (auto& [unused, profile] : media.get_child("MediaProfiles"))
		{
			profile.erase("AudioEncoder");
			profile.erase("AudioSource");
		}
	}
	return topology;
}

} // namespace
ConfigurationUi::ConfigurationUi(IOnvifServer& server) : server_(server)
{
}
std::string ConfigurationUi::Read()
{
	std::lock_guard lock(mutex_);
	const auto catalogLock = server_.MediaProfilesManager()->Lock();
	std::string result = "{\"files\":[";
	bool first = true;
	for (const auto& file : Files)
	{
		const auto bytes = ReadDocument(server_, file);
		auto& snapshot = snapshots_[file];
		if (snapshot.bytes != bytes || snapshot.revision.empty())
			snapshot = {bytes, Revision()};
		Tree entry;
		entry.put("name", file);
		entry.put("revision", snapshot.revision);
		if (file == "users.config")
		{
			entry.put("document", PasswordJson(bytes, Parse(bytes), true));
		}
		else
			entry.put("document", bytes);
		if (file == "channels.config")
		{
			Tree audioDefaults;
			const auto document = Parse(bytes);
			for (const auto& [_, channel] : document.get_child("channels", Empty))
			{
				const auto token = channel.get<std::string>("token");
				Tree defaults;
				defaults.put("channel", token);
				for (const auto* type : {"AudioOutput", "AudioDecoder"})
					defaults.put_child(type, utility::media::ChannelTopology::DefaultAudioConfiguration(type, token));
				audioDefaults.push_back({"", std::move(defaults)});
			}
			entry.put_child("audio_output_defaults", std::move(audioDefaults));
		}
		if (!first)
			result += ',';
		first = false;
		result += Json(entry);
	}
	result += "],\"active_channels\":[";
	first = true;
	if (const auto* topology = server_.MediaProfilesManager()->Topology())
		for (const auto& [_, channel] : topology->Channels())
		{
			Tree summary;
			summary.put("token", channel.get<std::string>("token"));
			summary.put("name", channel.get<std::string>("name"));
			Tree configurations;
			for (const auto& [type, entries] : channel.get_child("media"))
			{
				Tree tokens;
				for (const auto& [unused, entry] : entries)
					if (auto token = entry.get_optional<std::string>("token"))
						tokens.push_back({"", Tree(*token)});
				if (!tokens.empty())
					configurations.put_child(type, tokens);
			}
			summary.put_child("configurations", configurations);
			if (!first)
				result += ',';
			first = false;
			result += Json(summary);
		}
	return result + "],\"metadata_enabled\":" + (server_.GetServerConfigs()->rtsp_metadata_enabled_ ? "true" : "false") +
				 ",\"restart_required\":" + (restart_required_ ? "true" : "false") + "}";
}
std::string ConfigurationUi::Change(const Tree& command)
{
	std::lock_guard lock(mutex_);
	const auto file = command.get<std::string>("file");
	std::unique_lock eventLock(*server_.GetServerConfigs()->event_config_mutex, std::defer_lock);
	if (file == "event.config")
		eventLock.lock();
	const auto catalogLock = server_.MediaProfilesManager()->Lock();
	if (std::find(Files.begin(), Files.end(), file) == Files.end())
		throw std::invalid_argument("Unknown configuration file");
	auto found = snapshots_.find(file);
	if (found == snapshots_.end() || command.get<std::string>("revision") != found->second.revision ||
			ReadDocument(server_, file) != found->second.bytes)
		throw utility::RuleFault("SettingsChanged", true);
	auto bytes = command.get<std::string>("document");
	// Validate exact JSON bytes first, including duplicate keys and JSON types.
	utility::ValidateConfig(file, bytes);
	auto candidate = Parse(bytes);
	if (file == "channels.config")
	{
		const utility::media::ChannelTopology topology(candidate);
		try
		{
			topology.ValidateAudioOutputDirectories();
		}
		catch (const std::invalid_argument&)
		{
			Tree error, issues;
			error.put("file", file);
			error.put("path", "/channels");
			error.put("message", "Each file-mode Audio Output needs an existing, writable capture directory.");
			issues.push_back({"", std::move(error)});
			throw utility::ConfigValidationError(std::move(issues));
		}
		for (std::size_t index = 0; const auto& [_, channel] : topology.Channels())
		{
			if (const auto path = channel.get_optional<std::string>("videoSource.input.path"))
				try
				{
					rtsp::ValidateFileVideoSource(*path);
				}
				catch (const std::invalid_argument& failure)
				{
					Tree error, issues;
					error.put("file", file);
					error.put("path", "/channels/" + std::to_string(index) + "/videoSource/input/path");
					error.put("message", failure.what());
					issues.push_back({"", std::move(error)});
					throw utility::ConfigValidationError(std::move(issues));
				}
			++index;
		}
		const auto& media = topology.Media();
		auto nodes = Parse(ReadDocument(server_, "ptz.config")).get_child("Nodes");
		ptz::NormalizeNodes(nodes, media, true);
		ValidateMedia(media, media, server_.GetServerConfigs()->rtsp_metadata_enabled_, server_.ConfigsPath(),
									server_.GetServerConfigs()->HttpAddress());
	}
	if (file == "common.config")
	{
		const auto low = candidate.get<unsigned>("rtp.port_min", 50000);
		const auto high = candidate.get<unsigned>("rtp.port_max", 50199);
		if (low == 0 || low % 2 != 0 || high <= low || high % 2 != 1)
			throw std::invalid_argument("Invalid RTP port range");
	}
	if (file == "users.config")
	{
		const auto previous = Parse(found->second.bytes);
		RestorePasswords(candidate, previous);
		const auto& users = candidate.get_child("users");
		if (std::none_of(users.begin(), users.end(), [](const auto& entry) {
			return entry.second.template get<std::string>("type") == "administrator" &&
					 entry.second.template get<bool>("enabled");
		}))
			throw utility::RuleFault("LastAdministrator", false);
		bytes = PasswordJson(bytes, candidate, false);
		utility::ValidateConfig(file, bytes);
	}
	const auto media = server_.MediaProfilesManager();
	if (file == "ptz.config")
	{
		auto nodes = candidate.get_child("Nodes");
		ptz::NormalizeNodes(nodes, media->ReaderWriter()->ConfigsTree(), media->Topology());
	}
	const bool isMedia = file == "media_profiles.config";
	bool restart = !isMedia;
	if (isMedia)
	{
		if (Parse(found->second.bytes) != media->ReaderWriter()->ConfigsTree())
			throw utility::RuleFault("SettingsChanged", true);
		if (media->Topology())
			for (auto& [_, profile] : candidate.get_child("MediaProfiles"))
			{
				if (profile.get_child_optional("channel"))
					continue;
				for (const auto& type : CONFIGURATION_ENUMERATION)
					if (const auto token = profile.get<std::string>(type, ""); !token.empty())
					{
						profile.put("channel", std::string(media->Topology()->Owner(type, token)));
						break;
					}
			}
		auto nodes = Parse(ReadDocument(server_, "ptz.config")).get_child("Nodes");
		ptz::NormalizeNodes(nodes, candidate, media->Topology());
		ValidateMedia(candidate, media->ReaderWriter()->ConfigsTree(), server_.GetServerConfigs()->rtsp_metadata_enabled_,
									server_.ConfigsPath(), server_.GetServerConfigs()->HttpAddress());
		restart = !OnlyLiveMedia(candidate, media->ReaderWriter()->ConfigsTree());
		for (auto& [type, catalog] : candidate)
			for (auto& [_, config] : catalog)
				if (config.get_child_optional("UseCount"))
				{
					unsigned count = 0;
					for (const auto& [__, profile] : candidate.get_child("MediaProfiles"))
						if (profile.get<std::string>(type == "VideoEncoderConfigurations" ? "VideoEncoder" : type, "") ==
								config.get<std::string>("token"))
							++count;
					config.put("UseCount", count);
				}
		bytes = utility::media::MediaConfigJson(candidate);
		utility::ValidateConfig(file, bytes);
	}
	if (isMedia && media->Topology())
	{
		auto& live = media->ReaderWriter()->ConfigsTree();
		live.swap(candidate);
		try
		{
			media->ReaderWriter()->Save();
		}
		catch (...)
		{
			live.swap(candidate);
			throw;
		}
	}
	else
	{
		utility::media::ConfigsReaderWriter writer(server_.ConfigsPath() + "/" + file);
		writer.Read();
		writer.BeforeSave([&](const std::string& json) { utility::ValidateConfig(file, json); });
		// File saves preserve empty arrays/objects and numeric types exactly as entered.
		writer.SaveJson(bytes);
		if (isMedia)
		{
			media->ReaderWriter()->ConfigsTree() = std::move(candidate);
			try
			{
				server_.Metadata()->Refresh();
			}
			catch (const std::exception&)
			{
				restart = true;
			}
		}
	}
	found->second = {bytes, Revision()};
	restart_required_ = restart_required_ || restart;
	server_.GetServerConfigs()->journal->Add("info", "system", "configuration", "Configuration saved: " + file);
	return std::string("{\"status\":\"saved\",\"restart_required\":") + (restart ? "true" : "false") + "}";
}

std::string ConfigurationUi::LiveAudioJson()
{
	auto& manager = *server_.MediaProfilesManager();
	if (live_audio_revision_.empty() || live_catalog_revision_ != manager.Revision())
	{
		live_audio_revision_ = Revision();
		live_catalog_revision_ = manager.Revision();
	}
	const auto& media = manager.ReaderWriter()->ConfigsTree();
	Tree profiles, encoders;
	for (const auto& [_, profile] : media.get_child("MediaProfiles", Empty))
	{
		const auto source = profile.get<std::string>("AudioSource", "");
		const auto channel = profile.get<std::string>("channel", "");
		if (source.empty() || channel.empty())
			continue;
		Tree item;
		item.put("token", profile.get<std::string>("token"));
		item.put("name", profile.get<std::string>("Name"));
		item.put("channel", channel);
		item.put("encoder", profile.get<std::string>("AudioEncoder", ""));
		profiles.push_back({"", std::move(item)});
	}
	for (const auto& [_, encoder] : media.get_child("AudioEncoder", Empty))
	{
		const auto token = encoder.get<std::string>("token");
		const auto& active = utility::media::ResolveAudioFormat(encoder);
		if (!manager.Topology())
			break;
		Tree item, rates, references;
		item.put("token", token);
		item.put("name", encoder.get<std::string>("Name"));
		item.put("variant", std::string(active.name));
		item.put("channel", std::string(manager.Topology()->Owner("AudioEncoder", token)));
		item.put("bitrate", active.bitrate);
		for (const auto& format : utility::media::ForwardAudioFormats)
			if (active.variant == format.variant && active.sampleRate == format.sampleRate)
				rates.push_back({"", Tree(std::to_string(format.bitrate))});
		item.put_child("BitrateList", rates);
		for (const auto& reference : manager.ReferencingProfiles("AudioEncoder", token))
		{
			Tree profile;
			profile.put("token", reference);
			profile.put("name", manager.GetProfileByToken(reference).get<std::string>("Name"));
			references.push_back({"", std::move(profile)});
		}
		item.put_child("profiles", references);
		encoders.push_back({"", std::move(item)});
	}
	const auto array = [](const Tree& items) {
		std::string result = "[";
		for (const auto& [_, item] : items)
		{
			if (result.size() > 1)
				result += ',';
			result += Json(item);
		}
		return result + ']';
	};
	return "{\"revision\":\"" + live_audio_revision_ + "\",\"profiles\":" + array(profiles) +
			",\"encoders\":" + array(encoders) + "}";
}

std::string ConfigurationUi::ReadLiveAudio()
{
	std::lock_guard lock(mutex_);
	const auto catalogLock = server_.MediaProfilesManager()->Lock();
	return LiveAudioJson();
}

std::string ConfigurationUi::ChangeLiveAudio(const Tree& command)
{
	std::lock_guard lock(mutex_);
	auto& manager = *server_.MediaProfilesManager();
	const auto catalogLock = manager.Lock();
	std::set<std::string> fields;
	for (const auto& [key, value] : command)
		if ((key != "revision" && key != "profile" && key != "encoder" && key != "bitrate") || !value.empty() ||
				!fields.insert(key).second)
			throw std::invalid_argument("Invalid live audio request");
	if (live_audio_revision_.empty() || live_catalog_revision_ != manager.Revision() ||
			command.get<std::string>("revision") != live_audio_revision_)
		throw utility::RuleFault("SettingsChanged", true);
	const auto profile = command.get<std::string>("profile");
	const auto encoder = command.get<std::string>("encoder");
	const auto bitrate = command.get_optional<int>("bitrate");
	if (fields.contains("bitrate") && !bitrate)
		throw std::invalid_argument("Invalid live audio bitrate");

	auto& topology = snapshots_["channels.config"];
	const auto before = ReadDocument(server_, "channels.config");
	const auto canRebase = !topology.revision.empty() && (topology.bytes == before ||
			WithoutLiveAudio(Parse(topology.bytes)) == WithoutLiveAudio(Parse(before)));
	const auto previousRevision = canRebase ? topology.revision : std::string{};
	try
	{
		manager.SetForwardAudio("AudioEncoder", encoder, {}, {}, bitrate ? std::optional<int>(*bitrate) : std::nullopt,
				profile);
	}
	catch (const configuration_conflict&)
	{
		// A mismatched active channel is an invalid selection. A conflict with
		// the saved topology needs a refresh before retrying.
		if (!manager.Compatible(manager.GetProfileByToken(profile), "AudioEncoder", encoder))
			throw std::invalid_argument("The audio encoder belongs to another channel");
		throw utility::RuleFault("SettingsChanged", true);
	}
	const auto after = ReadDocument(server_, "channels.config");
	if (topology.bytes != after || topology.revision.empty())
		topology = {after, Revision()};
	Tree saved;
	saved.put("previous_revision", previousRevision);
	saved.put("revision", topology.revision);
	saved.put("document", after);
	return "{\"audio\":" + LiveAudioJson() + ",\"topology\":" + Json(saved) + "}";
}
} // namespace osrv
