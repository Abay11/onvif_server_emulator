#pragma once

#include "HttpServerFwd.h"
#include "IOnvifServer.h"
#include "Logger.h"
#include "utility/SystemJournal.h"
#include "utility/DetectorControls.h"
#include "utility/ReplayConfiguration.h"
#include "RtspServer.h"

#include "utility/HttpDigestHelper.h"

#include "onvif_services/discovery_service.h"

#include <boost/asio/io_context.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// namespace onvif server
namespace osrv
{
namespace event { class EventSource; }
namespace ptz { class Controller; }
namespace osd { class Catalog; }
namespace device_io { class Controller; }
namespace rtsp { class ReceiverConnections; }
enum class AUTH_SCHEME
{
	NONE = 0,
	WSS,
	DIGEST,
	DIGEST_WSS,
};


struct ServerConfigs
{
	std::weak_ptr<event::EventSource> event_source;
	std::shared_ptr<ptz::Controller> ptz_controller;
	std::shared_ptr<osd::Catalog> osd;
	std::shared_ptr<device_io::Controller> device_io;
	std::shared_ptr<RecordingArchive> archive;
	std::shared_ptr<const RecordingArchive::Tree> recording_capabilities;
	bool receiver_enabled = false;
	std::atomic<unsigned> replay_session_timeout{replay::DefaultSessionTimeout};
	std::function<void(const std::string&)> prepare_replay;
	std::function<void(const std::string&)> remove_replay;
	std::shared_ptr<std::mutex> event_config_mutex = std::make_shared<std::mutex>();
	std::shared_ptr<DetectorControls> detectors = std::make_shared<DetectorControls>();
	std::shared_ptr<SystemJournal> journal = std::make_shared<SystemJournal>();

	// Installed by the executable; invoked only after the reboot response is sent.
	std::function<void()> reboot;
	std::shared_ptr<std::atomic_bool> reboot_pending = std::make_shared<std::atomic_bool>(false);

	std::string ipv4_address_;
	std::string http_port_;
	std::string https_port_ = "8443";
	bool http_enabled_ = true;
	bool https_enabled_ = true;
	std::string tls_certificate_;
	std::string tls_private_key_;
	std::string rtsp_port_;

	bool enabled_http_port_forwarding = false;
	unsigned short forwarded_http_port = 0;
	bool enabled_rtsp_port_forwarding = false;
	unsigned short forwarded_rtsp_port = 0;

	// Client-visible endpoints are independent of socket bind addresses.
	std::string advertised_ipv4_ = "127.0.0.1";
	std::string advertised_web_scheme_ = "auto";
	unsigned short advertised_http_port_ = 0;
	unsigned short advertised_https_port_ = 0;
	unsigned short advertised_rtsp_port_ = 0;
	unsigned short advertised_pullpoint_port_ = 0;
	unsigned short rtp_port_min_ = 50000;
	unsigned short rtp_port_max_ = 50199;

	bool AdvertiseHttps() const;
	std::string PlainHttpAddress() const;
	std::string HttpAddress() const;
	std::string HttpsAddress() const;
	std::string RtspAddress() const;
	std::string LocalRtspAddress() const;
	std::string PullPointAddress(unsigned short listen_port, bool use_http_port) const;

	std::vector<osrv::auth::UserAccount> system_users_;
	AUTH_SCHEME auth_scheme_{};
	std::shared_ptr<utility::digest::IDigestSession> digest_session_;

	std::shared_ptr<boost::asio::io_context> io_context_;

	// milliseconds
	unsigned short network_delay_simulation_ = 0;


	std::string rtsp_streaming_file_;
	bool rtsp_metadata_enabled_ = true;
	bool initialize_recording_archive_ = false;
};

class Server : public IOnvifServer
{
public:
	Server(const std::string& /*configs_dir*/, std::shared_ptr<ILogger> /*log*/);
	Server(const ILogger&) = delete;
	Server(ILogger&&) = delete;
	~Server();

	void init(std::function<void()> reboot = {});

	// throws exceptions in error
	void run();

private:
	void stop_events();
	// ILogger& logger_;

	// std::shared_ptr<osrv::HttpServer> http_server_instance_ = nullptr;

	// osrv::ServerConfigs server_configs_;

	std::shared_ptr<HttpServer> https_server_;
	rtsp::Server* rtspServer_ = nullptr;
	std::shared_ptr<event::EventSource> event_source_;
	std::jthread archiveScheduler_;
	std::unique_ptr<rtsp::ReceiverConnections> receiverConnections_;

	std::shared_ptr<boost::asio::io_context> io_context_;
	std::shared_ptr<boost::asio::io_context::work> io_context_work_;
	std::shared_ptr<std::thread> io_context_thread_;
};

std::shared_ptr<ServerConfigs> read_server_configs(const std::string& /*config_path*/);

} // namespace osrv
