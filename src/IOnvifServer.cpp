#include "../include/IOnvifServer.h"

#include "../utility/AuthHelper.h"
#include "../utility/ConfigValidation.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/AnalyticsReader.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/ChannelTopology.h"

#include "../Server.h"
#include "../utility/MetadataConfiguration.h"

#include "../onvif_services/IOnvifService.h"

#include "../HttpServer.h"

#include "onvif_services/service_configs.h"

#include "../onvif_services/analytics_service.h"
#include "../onvif_services/device_service.h"
#include "../onvif_services/deviceio_service.h"
#include "../onvif_services/imaging_service.h"
#include "../onvif_services/media2_service.h"
#include "../onvif_services/media_service.h"
#include "../onvif_services/ptz_service.h"
#include "../onvif_services/recording_search_service.h"
#include "../onvif_services/recording_control_service.h"
#include "../onvif_services/receiver_service.h"
#include "../onvif_services/replay_control_service.h"

#include <format>

static const std::string PROFILES_CONFIG_FILE{"media_profiles"};

namespace osrv
{
std::shared_ptr<IOnvifService> OnvifServiceFactory::Create(const std::string& service_uri,
																													 std::shared_ptr<IOnvifServer> srv)
{
	if (SERVICE_URI::ANALYTICS == service_uri)
	{
		return std::make_shared<AnalyticsService>(service_uri, "analytics", srv);
	}

	if (SERVICE_URI::DEVICE == service_uri)
	{
		return std::make_shared<DeviceService>(service_uri, "device", srv);
	}

	if (SERVICE_URI::DEVICEIO == service_uri)
	{
		return std::make_shared<DeviceIOService>(service_uri, "device_io", srv);
	}

	if (SERVICE_URI::IMAGING == service_uri)
	{
		return std::make_shared<ImagingService>(service_uri, "imaging", srv);
	}

	if (SERVICE_URI::MEDIA == service_uri)
	{
		return std::make_shared<MediaService>(service_uri, "media", srv);
	}

	if (SERVICE_URI::MEDIA2 == service_uri)
	{
		return std::make_shared<Media2Service>(service_uri, "media2", srv);
	}

	if (SERVICE_URI::PTZ == service_uri)
	{
		return std::make_shared<PTZService>(service_uri, "ptz", srv);
	}

	if (SERVICE_URI::REPLAY == service_uri)
	{
		return std::make_shared<ReplayControlService>(service_uri, "replay_control", srv);
	}

	if (SERVICE_URI::RECORDING == service_uri)
	{
		return std::make_shared<RecordingControlService>(service_uri, "recording_control", srv);
	}

	if (SERVICE_URI::RECEIVER == service_uri)
		return std::make_shared<osrv::ReceiverService>(service_uri, "receiver", srv);

	if (SERVICE_URI::SEARCH == service_uri)
	{
		return std::make_shared<RecordingSearchService>(service_uri, "recording_search", srv);
	}

	throw std::runtime_error("Unknown service URI!");
}

IOnvifServer::IOnvifServer(const std::string& configs_path, std::shared_ptr<ILogger> logger)
		: configs_path_(configs_path), logger_(logger), http_server_(new osrv::HttpServer()),
			media_profiles_manager_(std::make_shared<utility::media::MediaProfilesManager>(
					ConfigPath(configs_path_, ConfigName(PROFILES_CONFIG_FILE))))
{
	media_profiles_manager_->ReaderWriter()->BeforeSave([](const std::string& candidate) {
		utility::ValidateConfig("media_profiles.config", candidate);
	});
}

std::shared_ptr<metadata::Control> IOnvifServer::Metadata()
{
	if (!metadata_control_)
	{
		metadata_control_ = std::make_shared<metadata::Control>(*media_profiles_manager_, *server_configs_, configs_path_);
		media_profiles_manager_->ReaderWriter()->OnSave([weak = std::weak_ptr<metadata::Control>(metadata_control_)] {
			if (auto control = weak.lock()) control->Refresh();
		});
	}
	return metadata_control_;
}

std::shared_ptr<utility::AnalyticsRules> IOnvifServer::Rules()
{
	if (!analytics_rules_)
	{
		auto manager = media_profiles_manager_;
		auto images = utility::lpr::LoadImages(configs_path_, server_configs_->HttpAddress());
		auto faces = utility::face::LoadImages(configs_path_, server_configs_->HttpAddress());
		auto serve = [&](const std::string& path, const std::string& content) {
			auto bytes = std::make_shared<const std::string>(content);
			http_server_->resource[path]["GET"] = [bytes](std::shared_ptr<HttpServer::Response> response,
																										std::shared_ptr<HttpServer::Request>) {
				SimpleWeb::CaseInsensitiveMultimap headers;
				headers.emplace("Content-Type", "image/png");
				response->write(SimpleWeb::StatusCode::success_ok, *bytes, headers);
			};
		};
		for (size_t index = 0; index < images.size(); ++index)
		{
			auto route = [&](bool plate) {
				auto path = utility::lpr::ImagePath(index, plate);
				path.insert(path.size() - 4, "\\"); // Match the filename dot literally.
				return "^" + path + "$";
			};
			serve(route(true), images[index].plate.bytes);
			serve(route(false), images[index].vehicle.bytes);
			auto scenePath = utility::lpr::SceneImagePath(index);
			scenePath.insert(scenePath.size() - 4, "\\");
			serve("^" + scenePath + "$", images[index].scene.bytes);
		}
		for (size_t index = 0; index < faces.size(); ++index)
		{
			auto path = utility::face::ImagePath(index);
			path.insert(path.size() - 4, "\\");
			serve("^" + path + "$", faces[index].image.bytes);
 auto previewPath = utility::face::SceneImagePath(index);
 previewPath.insert(previewPath.size() - 4, "\\");
 serve("^" + previewPath + "$", faces[index].preview.bytes);
		}
		analytics_rules_ = std::make_shared<utility::AnalyticsRules>(
				manager->ReaderWriter()->ConfigsTree(),
				[manager](const std::string& token, const pt::ptree& rules) {
					auto& cfg =
							utility::AnalyticsConfigurationReaderByToken(token, manager->ReaderWriter()->ConfigsTree()).Config();
					auto backup = cfg;
					cfg.put_child("rules", rules);
					try
					{
						manager->ReaderWriter()->Save();
					}
					catch (...)
					{
						cfg.swap(backup);
						throw;
					}
				},
				std::chrono::system_clock::now, std::move(images), std::move(faces));
	}
	analytics_rules_->BindControls(server_configs_->detectors);
	return analytics_rules_;
}

const std::string& IOnvifServer::ConfigsPath() const
{
	return configs_path_;
}

std::shared_ptr<IOnvifService> IOnvifServer::AnalyticsService()
{
	if (!analytics_service_)
	{
		analytics_service_ = OnvifServiceFactory().Create(SERVICE_URI::ANALYTICS, shared_from_this());
	}

	return analytics_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::DeviceService()
{
	if (!device_service_)
	{
		device_service_ = OnvifServiceFactory().Create(SERVICE_URI::DEVICE, shared_from_this());
	}

	return device_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::DeviceIOService()
{
	if (!deviceio_service_)
	{
		deviceio_service_ = OnvifServiceFactory().Create(SERVICE_URI::DEVICEIO, shared_from_this());
	}

	return deviceio_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::ImagingService()
{
	if (!imaging_service_)
	{
		imaging_service_ = OnvifServiceFactory().Create(SERVICE_URI::IMAGING, shared_from_this());
	}

	return imaging_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::MediaService()
{
	if (!media_service_)
	{
		media_service_ = OnvifServiceFactory().Create(SERVICE_URI::MEDIA, shared_from_this());
	}

	return media_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::Media2Service()
{
	if (!media2_service_)
	{
		media2_service_ = OnvifServiceFactory().Create(SERVICE_URI::MEDIA2, shared_from_this());
	}

	return media2_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::PTZService()
{
	if (!ptz_service_)
	{
		ptz_service_ = OnvifServiceFactory().Create(SERVICE_URI::PTZ, shared_from_this());
	}

	return ptz_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::RecordingControlService()
{
	if (!recording_control_service_)
		recording_control_service_ = OnvifServiceFactory().Create(SERVICE_URI::RECORDING, shared_from_this());
	return recording_control_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::ReceiverService()
{
	if (!receiver_service_)
		receiver_service_ = OnvifServiceFactory().Create(SERVICE_URI::RECEIVER, shared_from_this());
	return receiver_service_;
}

std::optional<RecordingArchive::Source> IOnvifServer::RecordingSource(const std::string& channel,
																																			const std::string& profile) const
{
	const auto& manager = std::as_const(*media_profiles_manager_);
	const auto* topology = manager.Topology();
	if (!topology)
		return std::nullopt;
	try
	{
		const auto& selected = manager.GetProfileByToken(profile);
		if (selected.get<std::string>("channel", "") != channel)
			return std::nullopt;
		const auto& channels = topology->Channels();
		const auto configured = std::ranges::find_if(channels, [&](const auto& item) {
			return item.second.template get<std::string>("token") == channel;
		});
		const auto source = selected.get<std::string>("VideoSource", "");
		const auto encoder = selected.get<std::string>("VideoEncoder", "");
		if (configured == channels.end() || source.empty() || encoder.empty())
			return std::nullopt;
		RecordingArchive::Source result;
		result.channel = channel;
		result.profile = profile;
		result.videoSource = manager.GetConfigByToken(source, "VideoSource").get<std::string>("SourceToken");
		result.name = configured->second.get<std::string>("name");
		result.address = server_configs_->HttpAddress() + "onvif/device_service";
		result.video = manager.GetConfigByToken(encoder, "VideoEncoder");
		const auto audio = selected.get<std::string>("AudioEncoder", "");
		if (!audio.empty() && !selected.get<std::string>("AudioSource", "").empty())
			result.audio = manager.GetConfigByToken(audio, "AudioEncoder");
		result.metadata = !selected.get<std::string>("Metadata", "").empty();
		return result;
	}
	catch (const no_such_profile&)
	{
		return std::nullopt;
	}
}

bool IOnvifServer::RecordingProfileAvailable(const std::string& channel, const std::string& profile) const
{
	return RecordingSource(channel, profile).has_value();
}

std::vector<RecordingArchive::Source> IOnvifServer::RecordingSources() const
{
	const auto& manager = std::as_const(*media_profiles_manager_);
	const auto lock = manager.Lock();
	std::vector<RecordingArchive::Source> sources;
	for (const auto& [_, profile] : manager.ReaderWriter()->ConfigsTree().get_child("MediaProfiles"))
		if (auto source = RecordingSource(profile.get<std::string>("channel", ""), profile.get<std::string>("token")))
			sources.push_back(std::move(*source));
	return sources;
}

std::shared_ptr<IOnvifService> IOnvifServer::RecordingSearchService()
{
	if (!recording_search_service_)
	{
		recording_search_service_ = OnvifServiceFactory().Create(SERVICE_URI::SEARCH, shared_from_this());
	}

	return recording_search_service_;
}

std::shared_ptr<IOnvifService> IOnvifServer::ReplayControlService()
{
	if (!replay_control_service_)
	{
		replay_control_service_ = OnvifServiceFactory().Create(SERVICE_URI::REPLAY, shared_from_this());
	}

	return replay_control_service_;
}

const std::shared_ptr<ILogger> IOnvifServer::Logger() const
{
	return logger_;
}

std::shared_ptr<HttpServer> IOnvifServer::GetHttpServer() const
{
	return http_server_;
}

std::shared_ptr<ServerConfigs> IOnvifServer::GetServerConfigs()
{
	return server_configs_;
}

const std::shared_ptr<ServerConfigs> IOnvifServer::GetServerConfigs() const
{
	return server_configs_;
}

const std::shared_ptr<pt::ptree>& IOnvifServer::ProfilesConfig() const
{
	return profiles_config_;
}

std::string IOnvifServer::ServerAddress() const
{
	return server_configs_->HttpAddress();
}

} // namespace osrv
