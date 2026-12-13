#pragma once

#include "ForwardAudio.h"

#include <boost/property_tree/ptree.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <utility>

namespace osrv
{
using namespace std::string_literals;

static const std::array CONFIGURATION_ENUMERATION{"All"s,					 "VideoSource"s, "VideoEncoder"s, "AudioSource"s,
																									"AudioEncoder"s, "AudioOutput"s, "AudioDecoder"s, "Metadata"s,
																									"Analytics"s,		 "PTZ"s,				 "Receiver"s};

enum CONFIGURATION_TYPE : int
{
	ALL = 0,
	VIDEOSOURCE,
	VIDEOENCODER,
	AUDIOSOURCE,
	AUDIOENCODER,
	AUDIOOUTPUT,
	AUDIODECODER,
	METADATA,
	ANALYTICS,
	PTZ,
	RECEIVER
};

class well_formed : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "XML Well-formed violation occurred.";
	}
};


class no_such_profile : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "No such profile";
	}
};

class invalid_token : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "No such configuration token";
	}
};

class invalid_config_type : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "No such configuration type";
	}
};

class deletion_of_fixed_profile : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "A fixed Profile cannot be deleted";
	}
};

class profile_exists : public std::exception
{
public:
	const char* what() const noexcept override { return "A profile with the requested token already exists"; }
};

class profile_capacity_reached : public std::exception
{
public:
	const char* what() const noexcept override { return "The maximum number of profiles has been reached"; }
};

class no_entity : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "No such PTZ node on the device";
	}
};

class incomplete_configuration : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "The specified media profile does contain either unused sources or encoder configurations without a "
					 "corresponding source.";
	}
};

class no_config : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "The requested configuration does not exist.";
	}
};

class invalid_module : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "The suggested module configuration is not valid on the device.";
	}
};

class name_already_existent : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "The same analytics module name exists already in the configuration.";
	}
};

class too_many_modules : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "There are not enough resources in the device to add the analytics modules to the configuration.";
	}
};

class configuration_conflict : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "The device cannot create the analytics modules without creating a conflicting configuration.";
	}
};

class rule_not_existent : public std::exception
{
public:
	const char* what() const noexcept override
	{
		return "The rule option type does not exist.";
	}
};

} // namespace osrv

namespace utility::media
{
// Preserves empty array types in the PropertyTree-backed media catalogs.
std::string MediaConfigJson(const boost::property_tree::ptree& tree);
std::string ChannelConfigJson(const boost::property_tree::ptree& tree);

// NOTE, before any operation you should load configuration with Read()
// Otherwise correct work not guaranteed
class ChannelTopology;

class ConfigsReaderWriter
{
public:
	explicit ConfigsReaderWriter(const std::string& filePath);

	// read configs from JSON file
	void Read();
	// Persist the current catalog. Callers that only change analytics settings can skip route refresh.
	void Save(bool notify = true) const;
	// Validate and persist exact JSON bytes, preserving empty arrays and objects.
	void SaveJson(const std::string& candidate, bool notify = true) const;
	void BeforeSave(std::function<void(const std::string&)> validate) { before_save_ = std::move(validate); }
	void UseSnapshot(const boost::property_tree::ptree& tree,
									 std::function<void(const boost::property_tree::ptree&)> persist);
	void BeforePublish(std::function<void()> callback) { before_publish_ = std::move(callback); }
	void OnSave(std::function<void()> callback) { on_save_ = std::move(callback); }
	// reset all changes to the initial state how it was at the first Read() using backup instance.
	// it also writes backup instance state into a file calling Save() automatically.
	void Reset();

	boost::property_tree::ptree& ConfigsTree()
	{
		return *configsTree_;
	};
	const boost::property_tree::ptree& ConfigsTree() const
	{
		return *configsTree_;
	};

	std::shared_ptr<boost::property_tree::ptree> SharedConfigs()
	{
		return configsTree_;
	}

private:
	std::function<void(const std::string&)> before_save_;
	std::function<void()> before_publish_, on_save_;
	std::function<void(const boost::property_tree::ptree&)> persist_;
	const std::string filePath_;
	std::shared_ptr<boost::property_tree::ptree> configsTree_;
	std::unique_ptr<boost::property_tree::ptree> configsTreeBackup_; // used for reset operation
};

// Hold Lock() across reads that retain references and across edits through ReaderWriter().
struct JpegSettings;

class MediaProfilesManager
{
public:
	explicit MediaProfilesManager(const std::string& filePath);
	void ActivateTopology(const std::string& path);
	void InitializeProfileCapacity(int configured);
	std::size_t ProfileCapacity() const { return profile_capacity_; }
	const ChannelTopology* Topology() const { return topology_.get(); }
	bool Compatible(const boost::property_tree::ptree& profile, std::string_view type, std::string_view token) const;
	const boost::property_tree::ptree& AudioOutputs() const;
	std::optional<ForwardAudio> EffectiveAudio(const boost::property_tree::ptree& profile) const;
	std::vector<std::string> ReferencingProfiles(std::string_view type, std::string_view token) const;
	void SetForwardAudio(std::string_view type, std::string_view token, std::optional<std::string> name,
										 std::optional<std::string> source, std::optional<int> bitrate,
										 std::optional<std::string> profile = {}, std::optional<int> sampleRate = {}) const;
	std::uint64_t Revision() const { return revision_; }
	std::unique_lock<std::recursive_mutex> Lock() const { return std::unique_lock(mutex_); }


	std::string Create(const std::string& profileName,
										 const std::vector<std::pair<std::string, std::string>>& configurations = {}, bool media2 = false,
										 std::optional<std::string> requestedToken = {}) const;
	void MetadataAvailable(bool available)
	{
		metadata_available_ = available;
	}
	void Delete(const std::string& profileToken) const;
	void AddConfiguration(const std::string& profileToken, const std::string& configType,
												const std::string& configToken) const;
	void AddConfigurations(const std::string& profileToken,
												 const std::vector<std::pair<std::string, std::string>>& configurations, bool media2 = false) const;
	void RemoveConfigurations(const std::string& profileToken,
														const std::vector<std::pair<std::string, std::string>>& configurations, bool media2 = false) const;
	void RemoveConfiguration(std::string_view profileToken, std::string_view configType,
													 std::string_view configToken = {}) const;

	boost::property_tree::ptree& GetProfileByToken(const std::string& token);
	const boost::property_tree::ptree& GetProfileByToken(const std::string& token) const;

	boost::property_tree::ptree GetProfileByToken(const std::string& token,
																								const std::vector<std::string>& configs) const;

	boost::property_tree::ptree& GetProfileByName(const std::string& name);

	const boost::property_tree::ptree& GetProfileByName(const std::string& name) const
	{
		return GetProfileByName(name);
	};

	const boost::property_tree::ptree& GetConfigByToken(std::string_view token, std::string_view configType) const;
	void SetVideoEncoder(std::string_view token, const JpegSettings& settings) const;
	void RenameVideoSourceConfiguration(std::string_view token, const std::string& name) const;
	void SetAudioBackchannelConfiguration(std::string_view type, std::string_view token,
																			 const std::string& name, std::optional<int> outputLevel) const;

	std::shared_ptr<boost::property_tree::ptree> SharedConfigs()
	{
		return readerWriter_->SharedConfigs();
	}

	// do not call Back on empty profiles list
	const boost::property_tree::ptree& Back() const;

	const ConfigsReaderWriter* ReaderWriter() const
	{
		return readerWriter_.get();
	}

	ConfigsReaderWriter* ReaderWriter()
	{
		return readerWriter_.get();
	}

	size_t GetUseCount(std::string_view /*token*/, std::string_view /*configType*/) const;

private:
	void ApplyConfigurations(boost::property_tree::ptree& profile,
													 const std::vector<std::pair<std::string, std::string>>& configurations, bool media2 = false) const;
	std::string newProfileToken(size_t n) const;
	boost::property_tree::ptree::iterator getProfileNode(std::string_view profileToken) const;

	mutable std::recursive_mutex mutex_;
	std::uint64_t revision_ = 0;
	std::shared_ptr<const ChannelTopology> topology_;
	std::size_t profile_capacity_ = std::numeric_limits<int>::max();
	bool metadata_available_ = true;
	std::unique_ptr<ConfigsReaderWriter> readerWriter_;
};

class ProfileConfigsHelper
{
public:
	explicit ProfileConfigsHelper(const boost::property_tree::ptree& profileTree);
	std::string ProfileToken() const;

private:
	const boost::property_tree::ptree& profileTree_;
};
} // namespace utility::media
