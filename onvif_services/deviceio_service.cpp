#include "deviceio_service.h"

#include "IOnvifServer.h"

#include "../onvif/OnvifRequest.h"
#include "../Server.h"
#include "../utility/ChannelTopology.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

// List of implemented methods
const std::string GetVideoSources{"GetVideoSources"};
const std::string GetAudioSources{"GetAudioSources"};
const std::string GetAudioOutputs{"GetAudioOutputs"};

namespace pt = boost::property_tree;

namespace osrv
{
pt::ptree DeviceIOCapabilities(IOnvifServer& server)
{
	const auto& manager = *server.MediaProfilesManager();
	const auto& catalog = manager.ReaderWriter()->ConfigsTree();
	const pt::ptree empty;
	pt::ptree attributes;
	attributes.put("AudioOutputs", manager.AudioOutputs().size());
	attributes.put("AudioSources", catalog.get_child("AudioSources", empty).size());
	if (const auto* topology = manager.Topology())
		attributes.put("VideoSources", topology->Channels().size());
	if (const auto configs = server.GetServerConfigs())
		attributes.put("DigitalInputs", configs->digital_inputs_.size());
	pt::ptree result;
	result.put_child("<xmlattr>", std::move(attributes));
	return result;
}

struct DeviceIOHandler : public OnvifRequestBase
{
private:
	const std::shared_ptr<IOnvifServer> onvif_srv_;

public:
	DeviceIOHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& serviceConfigs,
											 const std::shared_ptr<IOnvifServer>& srv, const std::string& operation)
			: OnvifRequestBase(operation, operation == "GetServiceCapabilities" ? auth::SECURITY_LEVELS::PRE_AUTH :
																									 auth::SECURITY_LEVELS::READ_MEDIA, xs, serviceConfigs), onvif_srv_(srv)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		pt::ptree response_node;

		const auto& manager = *onvif_srv_->MediaProfilesManager();
		if (name() == "GetServiceCapabilities")
			response_node.put_child("tmd:Capabilities", DeviceIOCapabilities(*onvif_srv_));
		else if (name() == GetAudioOutputs)
		{
			for (const auto& [_, audio] : manager.AudioOutputs())
				response_node.add("tmd:Token", audio.get<std::string>("token"));
		}
		else if (name() == GetAudioSources)
		{
			for (const auto& [_, audio] : manager.ReaderWriter()->ConfigsTree().get_child("AudioSources"))
				response_node.add("tmd:Token", audio.get<std::string>("Token"));
		}
		else if (const auto* topology = manager.Topology())
		{
			for (const auto& [_, channel] : topology->Channels())
				response_node.add("tmd:Token", channel.get<std::string>("videoSource.token"));
		}
		else
		{
			auto media_config = onvif_srv_->MediaService()->Configs();
			for (const auto& [_, video] : media_config->get_child("GetVideoSources"))
				response_node.add("tmd:Token", video.get<std::string>("token"));
		}
		envelope_tree.put_child("s:Body.tmd:" + name() + "Response", response_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

DeviceIOService::DeviceIOService(const std::string& service_uri, const std::string& service_name,
																 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)
{
	for (const auto& operation : {GetVideoSources, GetAudioSources, GetAudioOutputs, std::string("GetServiceCapabilities")})
		requestHandlers_.push_back(std::make_shared<DeviceIOHandler>(xml_namespaces_, configs_ptree_, srv, operation));
}

} // namespace osrv
