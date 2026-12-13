#include "MediaProfilesManager.h"
#include "../onvif/SceneDescription.h"
#include "ChannelTopology.h"
#include "VideoEncoding.h"

#include <boost/property_tree/json_parser.hpp>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <glib.h>
#include <regex>
#include <set>
#include <system_error>
#include <unistd.h>

namespace pt = boost::property_tree;

namespace utility::media
{
namespace
{
std::string Quote(const std::string& value)
{
	pt::ptree wrapper;
	wrapper.put("value", value);
	std::ostringstream output;
	pt::write_json(output, wrapper, false);
	const auto json = output.str();
	return json.substr(json.find(':') + 1, json.rfind('}') - json.find(':') - 1);
}
std::string MediaJson(const pt::ptree& tree, const std::string& key, bool mediaDocument, bool catalogEntry = false)
{
	static const std::set<std::string> arrays{"Filters", "rules", "supportedRules", "supportedSceneModules", "sceneModules", "AnalyticsModules", "analyticsModules",
		"compatibleModuleAnalytics", "CompatiblePtzNodes", "CompatibleAnalyticsConfigurations",
		"BitrateList", "SampleRateList", "FrameRatesSupported", "ProfilesSupported", "ResetTime"};
	if (tree.empty())
	{
		if (catalogEntry || arrays.contains(key) || key == "unassignedProfiles") return "[]";
		if (key == "Namespaces" || key == osrv::scene::TrackerSettingsKey)
			return "{}";
		return Quote(tree.data());
	}
	const bool array = key != "Namespaces" && tree.front().first.empty();
	std::string result = array ? "[" : "{";
	bool first = true;
	for (const auto& [name, child] : tree)
	{
		if (!first) result += ',';
		first = false;
		if (!array) result += Quote(name) + ':';
		if (key == osrv::scene::TrackerSettingsKey && name == osrv::scene::ClassificationLikelihood)
		{
			// Retain the numeric spelling so the topology's persisted snapshot compares equal on the next save.
			static const std::regex number(R"(-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?)");
			if (!std::regex_match(child.data(), number))
				throw std::invalid_argument("Invalid ObjectTracker classification likelihood");
			result += child.data();
		}
		else if (key == osrv::scene::TrackerSettingsKey && name == osrv::scene::IncludeBodyDescriptor)
			result += child.get_value<bool>() ? "true" : "false";
		else
			result += MediaJson(child, name, false, mediaDocument || key == "media");
	}
	return result + (array ? "]" : "}");
}
} // namespace
std::string MediaConfigJson(const pt::ptree& tree) { return MediaJson(tree, "", true); }

std::string ChannelConfigJson(const pt::ptree& tree) { return MediaJson(tree, "", false); }

ConfigsReaderWriter::ConfigsReaderWriter(const std::string& filePath) : filePath_(filePath)
{
}

void ConfigsReaderWriter::Read()
{
	if (!configsTreeBackup_)
	{
		// initial read
		configsTreeBackup_ = std::make_unique<pt::ptree>();
		pt::read_json(filePath_, *configsTreeBackup_);
		configsTree_ = std::make_unique<pt::ptree>(*configsTreeBackup_);
	}
	else
	{
		pt::ptree updated;
		pt::read_json(filePath_, updated);
		*configsTree_ = std::move(updated);
	}
}

void ConfigsReaderWriter::UseSnapshot(const pt::ptree& tree, std::function<void(const pt::ptree&)> persist)
{
	*configsTree_ = tree;
	configsTreeBackup_ = std::make_unique<pt::ptree>(tree);
	persist_ = std::move(persist);
}

void ConfigsReaderWriter::Save(bool notify) const
{
	if (!configsTree_)
	{
		// it's not initiated
		return;
	}

	if (persist_)
	{
		if (before_publish_)
			before_publish_();
		persist_(*configsTree_);
		if (notify && on_save_)
			on_save_();
		return;
	}
	std::ostringstream candidate;
	if (std::filesystem::path(filePath_).filename() == "media_profiles.config") candidate << MediaConfigJson(*configsTree_);
	else pt::write_json(candidate, *configsTree_);
	const auto json = candidate.str();
	SaveJson(json, notify);
}

void ConfigsReaderWriter::SaveJson(const std::string& json, bool notify) const
{
	if (before_save_) before_save_(json);

	auto temporary = filePath_ + ".XXXXXX";
	auto descriptor = mkstemp(temporary.data());
	if (descriptor < 0)
		throw std::system_error(errno, std::generic_category(), "Cannot create configuration temporary file");
	close(descriptor);
	try
	{
		std::ofstream os(temporary);
		os.exceptions(std::ios::failbit | std::ios::badbit);
		os << json;
		os.close();
		const auto current = std::filesystem::status(filePath_);
		if (std::filesystem::exists(current))
			std::filesystem::permissions(temporary, current.permissions());
		std::filesystem::rename(temporary, filePath_);
		if (notify && on_save_)
			on_save_();
	}
	catch (...)
	{
		std::error_code ignored;
		std::filesystem::remove(temporary, ignored);
		throw;
	}
}

void ConfigsReaderWriter::Reset()
{
	if (!configsTreeBackup_)
	{
		// it's not initiated
		return;
	}

	*configsTree_ = *configsTreeBackup_;
	Save();
}

MediaProfilesManager::MediaProfilesManager(const std::string& filePath)
{
	readerWriter_ = std::make_unique<ConfigsReaderWriter>(filePath);
	readerWriter_->Read();
}

void MediaProfilesManager::ActivateTopology(const std::string& path)
{
	topology_ = std::make_shared<ChannelTopology>(ChannelTopology::Load(path));
	readerWriter_->UseSnapshot(topology_->Media(), [this, topology = topology_, path, previous = topology_->Media()](
																									const pt::ptree& candidate) mutable {
		auto snapshot = candidate;
		topology->SaveMedia(path, previous, snapshot);
		previous.swap(snapshot);
		++revision_;
	});
}

void MediaProfilesManager::InitializeProfileCapacity(int configured)
{
	if (configured <= 0)
		throw std::invalid_argument("MaximumNumberOfProfiles must be positive");
	profile_capacity_ = std::max(static_cast<std::size_t>(configured),
			readerWriter_->ConfigsTree().get_child("MediaProfiles").size());
}

bool MediaProfilesManager::Compatible(const pt::ptree& profile, std::string_view type, std::string_view token) const
{
	if (!topology_)
		return true;
	const auto owner = topology_->Owner(type, token);
	const auto channel = profile.get<std::string>("channel", "");
	if (owner.empty() || (!channel.empty() && channel != owner))
		return false;

	const auto source = type == "VideoSource" ? std::string(token) : profile.get<std::string>("VideoSource", "");
	if (source.empty())
		return true;
	const auto ptz = type == "PTZ" ? std::string(token) : profile.get<std::string>("PTZ", "");
	const auto analytics = type == "Analytics" ? std::string(token) : profile.get<std::string>("Analytics", "");
	const auto& video = GetConfigByToken(source, "VideoSource");
	const pt::ptree empty;
	auto contains = [&](const char* list, const std::string& value) {
		return std::ranges::any_of(video.get_child(list, empty), [&](const auto& item) {
			return item.second.data() == value;
		});
	};
	return (ptz.empty() || contains("CompatiblePtzNodes", GetConfigByToken(ptz, "PTZ").get<std::string>("NodeToken"))) &&
				 (analytics.empty() || contains("CompatibleAnalyticsConfigurations", analytics));
}

const pt::ptree& MediaProfilesManager::AudioOutputs() const
{
	static const pt::ptree empty;
	return readerWriter_->ConfigsTree().get_child("AudioOutputs", empty);
}

std::optional<ForwardAudio> MediaProfilesManager::EffectiveAudio(const pt::ptree& profile) const
{
	const auto source = profile.get<std::string>("AudioSource", "");
	const auto encoder = profile.get<std::string>("AudioEncoder", "");
	if (source.empty() && encoder.empty())
		return {};
	if (source.empty() || encoder.empty() || !Compatible(profile, "AudioSource", source) ||
			!Compatible(profile, "AudioEncoder", encoder))
		throw osrv::incomplete_configuration();
	const auto physical = GetConfigByToken(source, "AudioSource").get<std::string>("SourceToken");
	if (topology_ && topology_->Owner("AudioSources", physical) != profile.get<std::string>("channel", ""))
		throw osrv::incomplete_configuration();
	return ForwardAudio{physical, &ResolveAudioFormat(GetConfigByToken(encoder, "AudioEncoder"))};
}

std::vector<std::string> MediaProfilesManager::ReferencingProfiles(std::string_view type, std::string_view token) const
{
	std::vector<std::string> result;
	for (const auto& [_, profile] : readerWriter_->ConfigsTree().get_child("MediaProfiles"))
		if (profile.get<std::string>(std::string(type), "") == token)
			result.push_back(profile.get<std::string>("token"));
	return result;
}

void MediaProfilesManager::SetVideoEncoder(std::string_view token, const JpegSettings& settings) const
{
	const auto lock = Lock();
	const auto& current = GetConfigByToken(token, "VideoEncoder");
	if (ReadJpegSettings(current) == settings)
		return;

	auto& tree = readerWriter_->ConfigsTree();
	auto backup = tree;
	try
	{
		for (const auto* catalog : {"VideoEncoder", "VideoEncoderConfigurations"})
		{
			auto& encoder = const_cast<pt::ptree&>(GetConfigByToken(token, catalog));
			encoder.put("Resolution.Width", settings.width);
			encoder.put("Resolution.Height", settings.height);
			encoder.put("RateControl.FrameRateLimit", settings.frameRate);
			encoder.put("Quality", settings.quality);
		}
		readerWriter_->Save();
	}
	catch (...)
	{
		tree = std::move(backup);
		throw;
	}
}

void MediaProfilesManager::RenameVideoSourceConfiguration(std::string_view token, const std::string& name) const
{
	const auto lock = Lock();
	auto& configuration = const_cast<pt::ptree&>(GetConfigByToken(token, "VideoSource"));
	if (configuration.get<std::string>("Name") == name)
		return;

	auto previous = configuration;
	configuration.put("Name", name);
	try
	{
		// A display name does not require updating live routes or stream settings.
		readerWriter_->Save(false);
	}
	catch (...)
	{
		configuration.swap(previous);
		throw;
	}
}

void MediaProfilesManager::SetForwardAudio(std::string_view type, std::string_view token,
		std::optional<std::string> name, std::optional<std::string> source, std::optional<int> bitrate,
		std::optional<std::string> profile, std::optional<int> sampleRate) const
{
	const auto lock = Lock();
	const bool encoder = type == "AudioEncoder";
	if (!encoder && type != "AudioSource")
		throw osrv::invalid_config_type();
	if (name && (!g_utf8_validate(name->data(), name->size(), nullptr) ||
							 g_utf8_strlen(name->data(), name->size()) > 64))
		throw std::invalid_argument("Audio configuration name must contain at most 64 UTF-8 characters");
	auto updated = GetConfigByToken(token, type);
	if (source)
	{
		const auto owner = topology_ ? topology_->Owner(type, token) : std::string_view{};
		const pt::ptree empty;
		const auto& inputs = readerWriter_->ConfigsTree().get_child("AudioSources", empty);
		if (encoder || (topology_ ? owner.empty() || topology_->Owner("AudioSources", *source) != owner
				: std::ranges::none_of(inputs, [&](const auto& entry) {
						return entry.second.template get<std::string>("Token") == *source;
					})))
			throw std::invalid_argument("Audio input is unavailable for this configuration");
		updated.put("SourceToken", *source);
	}
	if (!encoder && (bitrate || sampleRate))
		throw std::invalid_argument("Bitrate and sample rate apply to audio encoders");
	if (bitrate)
		updated.put("Bitrate", *bitrate);
	if (sampleRate)
		updated.put("SampleRate", *sampleRate);
	if (encoder)
		ResolveAudioFormat(updated);
	if (name)
		updated.put("Name", *name);

	auto& tree = readerWriter_->ConfigsTree();
	auto backup = tree;
	try
	{
		const_cast<pt::ptree&>(GetConfigByToken(token, type)) = std::move(updated);
		if (profile)
		{
			auto selected = getProfileNode(*profile);
			auto& profiles = tree.get_child("MediaProfiles");
			if (selected == profiles.end())
				throw osrv::no_such_profile();
			ApplyConfigurations(selected->second, {{std::string(type), std::string(token)}});
			if (!EffectiveAudio(selected->second))
				throw osrv::incomplete_configuration();
		}
		if (tree != backup)
			readerWriter_->Save();
	}
	catch (...)
	{
		tree = std::move(backup);
		throw;
	}
}

std::string MediaProfilesManager::Create(const std::string& profileName,
		const std::vector<std::pair<std::string, std::string>>& configurations, bool media2,
		std::optional<std::string> requestedToken) const
{
	const auto lock = Lock();
	auto& mediaProfilesTree = readerWriter_->ConfigsTree().get_child("MediaProfiles");
	if (requestedToken && std::ranges::any_of(mediaProfilesTree, [&](const auto& item) {
			return item.second.template get<std::string>("token") == *requestedToken;
		}))
		throw osrv::profile_exists();
	if (mediaProfilesTree.size() >= profile_capacity_)
		throw osrv::profile_capacity_reached();
	auto token = requestedToken ? std::move(*requestedToken) : newProfileToken(mediaProfilesTree.size());

	pt::ptree newProfileNode;
	newProfileNode.add("token", token);
	newProfileNode.add("fixed", false);
	newProfileNode.add("Name", profileName);
	ApplyConfigurations(newProfileNode, configurations, media2);

	auto backup = mediaProfilesTree;
	mediaProfilesTree.push_back(make_pair(std::string{}, newProfileNode));
	try
	{
		readerWriter_->Save();
	}
	catch (...)
	{
		mediaProfilesTree = std::move(backup);
		throw;
	}
	return token;
}

void MediaProfilesManager::Delete(const std::string& profileToken) const
{
	const auto lock = Lock();
	auto& mediaProfilesTree = readerWriter_->ConfigsTree().get_child("MediaProfiles");
	auto begin = mediaProfilesTree.begin();
	auto end = mediaProfilesTree.end();
	auto res_it = std::find_if(begin, end, [&profileToken](const auto& p) {
		return profileToken == p.second.template get<std::string>("token");
	});

	if (res_it == end)
		throw osrv::no_such_profile();

	if (res_it->second.get<std::string>("fixed") == "true")
		throw osrv::deletion_of_fixed_profile();

	auto backup = mediaProfilesTree;
	mediaProfilesTree.erase(res_it);
	try
	{
		readerWriter_->Save();
	}
	catch (...)
	{
		mediaProfilesTree = std::move(backup);
		throw;
	}
}

void MediaProfilesManager::ApplyConfigurations(
		pt::ptree& profile, const std::vector<std::pair<std::string, std::string>>& configurations, bool media2) const
{
	for (const auto& [type, token] : configurations)
	{
		if (std::ranges::find(osrv::CONFIGURATION_ENUMERATION, type) == osrv::CONFIGURATION_ENUMERATION.end())
			throw osrv::invalid_config_type();
		auto catalog = readerWriter_->ConfigsTree().get_child_optional(type);
		if (!catalog || std::ranges::none_of(*catalog, [&](const auto& item) {
					return item.second.template get<std::string>("token") == token;
				}))
			throw osrv::invalid_token();
		if (type == "AudioDecoder" && media2 && profile.get<std::string>("AudioOutput", "").empty())
			throw osrv::configuration_conflict();
		if (type == "Metadata" && !metadata_available_)
			throw osrv::no_config();
		if (topology_ && !profile.get_child_optional("channel"))
			profile.put("channel", std::string(topology_->Owner(type, token)));
		profile.put(type, token);
	}
	for (const auto& type : osrv::CONFIGURATION_ENUMERATION)
		if (const auto token = profile.get<std::string>(type, ""); !token.empty() && !Compatible(profile, type, token))
			throw osrv::configuration_conflict();
	if (!profile.get<std::string>("Metadata", "").empty() && profile.get<std::string>("VideoSource", "").empty() &&
			profile.get<std::string>("AudioSource", "").empty())
		throw osrv::configuration_conflict();
}

void MediaProfilesManager::AddConfiguration(const std::string& profileToken, const std::string& configType,
																						const std::string& configToken) const
{
	AddConfigurations(profileToken, {{configType, configToken}});
}

void MediaProfilesManager::AddConfigurations(
		const std::string& profileToken, const std::vector<std::pair<std::string, std::string>>& configurations, bool media2) const
{
	const auto lock = Lock();
	auto profile = getProfileNode(profileToken);
	auto updated = profile->second;
	ApplyConfigurations(updated, configurations, media2);
	auto backup = profile->second;
	profile->second = std::move(updated);
	try
	{
		readerWriter_->Save();
	}
	catch (...)
	{
		profile->second = std::move(backup);
		throw;
	}
}

void MediaProfilesManager::RemoveConfiguration(std::string_view profileToken, std::string_view configType,
																							 std::string_view configToken) const
{
	RemoveConfigurations(std::string(profileToken), {{std::string(configType), std::string(configToken)}});
}

void MediaProfilesManager::RemoveConfigurations(
		const std::string& profileToken, const std::vector<std::pair<std::string, std::string>>& configurations, bool media2) const
{
	const auto lock = Lock();
	auto profile = getProfileNode(profileToken);
	auto updated = profile->second;
	for (const auto& [type, token] : configurations)
	{
		if (std::ranges::find(osrv::CONFIGURATION_ENUMERATION, type) == osrv::CONFIGURATION_ENUMERATION.end())
			throw osrv::invalid_config_type();
		if (media2 && (type == "AudioOutput" || type == "AudioDecoder" || type == "PTZ"))
			updated.erase(type);
		else if (!token.empty())
		{
			auto found = std::ranges::find_if(updated, [&](const auto& field) {
				return (type == "All" || field.first == type) &&
							 std::ranges::find(osrv::CONFIGURATION_ENUMERATION.begin() + 1, osrv::CONFIGURATION_ENUMERATION.end(),
																 field.first) != osrv::CONFIGURATION_ENUMERATION.end() &&
							 field.second.data() == token;
			});
			if (found == updated.end())
				throw osrv::no_config();
			updated.erase(found);
		}
		else if (type == "All")
			for (const auto& name : osrv::CONFIGURATION_ENUMERATION)
				updated.erase(name);
		else
			updated.erase(type);
	}
	if (media2 && !profile->second.get<std::string>("AudioOutput", "").empty() &&
			updated.get<std::string>("AudioOutput", "").empty() && !updated.get<std::string>("AudioDecoder", "").empty())
		throw osrv::configuration_conflict();
	if (!updated.get<std::string>("Metadata", "").empty() && updated.get<std::string>("VideoSource", "").empty() &&
			updated.get<std::string>("AudioSource", "").empty())
		throw osrv::configuration_conflict();
	auto backup = profile->second;
	profile->second = std::move(updated);
	try
	{
		readerWriter_->Save();
	}
	catch (...)
	{
		profile->second = std::move(backup);
		throw;
	}
}

std::string MediaProfilesManager::newProfileToken(size_t n) const
{
	const auto& profiles = readerWriter_->ConfigsTree().get_child("MediaProfiles");
	while (true)
	{
		auto token = std::format("UserProfileToken{}", n++);
		if (std::ranges::none_of(
						profiles, [&](const auto& profile) { return profile.second.template get<std::string>("token") == token; }))
			return token;
	}
}

pt::ptree::iterator MediaProfilesManager::getProfileNode(std::string_view profileToken) const
{
	auto& mediaProfilesTree = readerWriter_->ConfigsTree().get_child("MediaProfiles");
	auto begin = mediaProfilesTree.begin();
	auto end = mediaProfilesTree.end();
	auto profile_it = std::find_if(begin, end, [&profileToken](const auto& p) {
		return profileToken == p.second.template get<std::string>("token");
	});

	if (profile_it == end)
		throw osrv::no_such_profile();

	return profile_it;
}

const boost::property_tree::ptree& MediaProfilesManager::GetProfileByToken(const std::string& token) const
{
	auto& profilesTree = readerWriter_->ConfigsTree().get_child("MediaProfiles");
	auto begin = profilesTree.begin();
	auto end = profilesTree.end();
	auto res_it = std::find_if(begin, end,
														 [&token](const auto& p) { return token == p.second.template get<std::string>("token"); });

	if (res_it == end)
	{
		throw osrv::no_such_profile();
	}

	return res_it->second;
}

boost::property_tree::ptree& MediaProfilesManager::GetProfileByToken(const std::string& token)
{
	return const_cast<boost::property_tree::ptree&>(
			const_cast<MediaProfilesManager const*>(this)->GetProfileByToken(token));
}

boost::property_tree::ptree MediaProfilesManager::GetProfileByToken(const std::string& token,
																																		const std::vector<std::string>& configs) const
{

	pt::ptree profileWithFilteredConfigs;

	for (const auto& profileConfig = GetProfileByToken(token); const auto& [name, tree] : profileConfig)
	{
		if (name == "token" || name == "fixed" || name == "Name" || std::ranges::find(configs, "All") != configs.end() ||
				std::ranges::find(configs, name) != configs.end())
		{
			profileWithFilteredConfigs.put(name, tree.data());
		}
	}

	return profileWithFilteredConfigs;
}

const boost::property_tree::ptree& MediaProfilesManager::GetConfigByToken(std::string_view token,
																																					std::string_view configType) const
{
	auto catalog = readerWriter_->ConfigsTree().get_child_optional(configType.data());
	if (!catalog) throw osrv::no_config{};
	auto& configsTree = *catalog;
	const auto res_it = std::ranges::find_if(
			configsTree, [&token](const auto& p) { return token == p.second.template get<std::string>("token"); });

	if (res_it == configsTree.end())
		throw osrv::no_config{};

	return res_it->second;
}

void MediaProfilesManager::SetAudioBackchannelConfiguration(std::string_view type, std::string_view token,
		const std::string& name, std::optional<int> outputLevel) const
{
	const auto lock = Lock();
	if (type != "AudioOutput" && type != "AudioDecoder")
		throw osrv::invalid_config_type();
	if (outputLevel && (type != "AudioOutput" || *outputLevel < ChannelTopology::AudioOutputLevelMin ||
												 *outputLevel > ChannelTopology::AudioOutputLevelMax))
		throw std::invalid_argument("Invalid audio output level");
	auto& config = const_cast<pt::ptree&>(GetConfigByToken(token, type));
	auto backup = config;
	config.put("Name", name);
	if (outputLevel)
		config.put("OutputLevel", *outputLevel);
	try
	{
		readerWriter_->Save();
	}
	catch (...)
	{
		config = std::move(backup);
		throw;
	}
}

boost::property_tree::ptree& MediaProfilesManager::GetProfileByName(const std::string& name)
{
	auto& profilesTree = readerWriter_->ConfigsTree().get_child("MediaProfiles");
	auto begin = profilesTree.begin();
	auto end = profilesTree.end();
	auto res_it = std::find_if(begin, end, [&name](const auto& p) { return name == p.second.template get<std::string>("Name"); });

	if (res_it == end)
	{
		throw osrv::no_such_profile();
	}

	return res_it->second;
}

const boost::property_tree::ptree& MediaProfilesManager::Back() const
{
	return readerWriter_->ConfigsTree().get_child("MediaProfiles").back().second;
}

size_t MediaProfilesManager::GetUseCount(std::string_view token, std::string_view configType) const
{
	size_t res = 0;
	for (const auto& profilesConfigs = readerWriter_->ConfigsTree().get_child("MediaProfiles", {});
			 const auto& [key, node] : profilesConfigs)
	{
		res += (int)(node.get<std::string>(configType.data(), "") == token);
	}

	return res;
}

ProfileConfigsHelper::ProfileConfigsHelper(const pt::ptree& profileTree) : profileTree_(profileTree)
{
}

std::string ProfileConfigsHelper::ProfileToken() const
{
	return profileTree_.get<std::string>("token");
}

} // namespace utility::media
