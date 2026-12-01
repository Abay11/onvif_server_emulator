#include "../utility/StreamTransport.h"
#include "metadata_handlers.h"
#include "audio_backchannel_handlers.h"
#include "../utility/MetadataConfiguration.h"
#include "analytics_service.h"
#include "media_service.h"
#include "ptz_service.h"
#include "../utility/ChannelTopology.h"

#include "../onvif/OnvifRequest.h"

#include "../Logger.h"
#include "../Server.h"
#include "../utility/HttpHelper.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/SoapHelper.h"
#include "../utility/XmlParser.h"
#include "media2_service.h"

#include "../HttpServer.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

#include <algorithm>
#include <format>
#include <glib.h>

namespace pt = boost::property_tree;

// the list of implemented methods
static const std::string GetAudioOutputs = "GetAudioOutputs";
static const std::string GetAudioSources = "GetAudioSources";
static const std::string GetProfile = "GetProfile";
static const std::string GetProfiles = "GetProfiles";
static const std::string GetSnapshotUri = "GetSnapshotUri";
static const std::string GetStreamUri = "GetStreamUri";
static const std::string GetVideoAnalyticsConfigurations = "GetVideoAnalyticsConfigurations";
static const std::string GetVideoSourceConfiguration = "GetVideoSourceConfiguration";
static const std::string GetVideoSourceConfigurations = "GetVideoSourceConfigurations";
static const std::string GetVideoSources = "GetVideoSources";

// soap helper functions
void fill_soap_media_profile(const pt::ptree& profile, pt::ptree& result,
														 const utility::media::MediaProfilesManager& media);

namespace osrv
{
namespace media
{
namespace
{
struct ProfileElement
{
	const pt::ptree& xml;
	std::string name;
	std::string uri;
	std::map<std::string, std::string> namespaces;

	std::vector<ProfileElement> Children() const
	{
		std::vector<ProfileElement> fields;
		for (const auto& [key, node] : xml)
		{
			if (key == "<xmlattr>" || key == "<xmlcomment>")
				continue;
			auto bindings = namespaces;
			if (const auto attrs = node.get_child_optional("<xmlattr>"))
				for (const auto& [attribute, value] : *attrs)
					if (attribute == "xmlns" || attribute.starts_with("xmlns:"))
						bindings[attribute == "xmlns" ? "" : attribute.substr(6)] = value.data();
			const auto colon = key.find(':');
			const auto prefix = colon == key.npos ? "" : key.substr(0, colon);
			fields.push_back({node, exns::get_element_without_ns(key), bindings[prefix], std::move(bindings)});
		}
		return fields;
	}

	void Require(std::string_view localName, std::string_view expectedUri) const
	{
		if (name != localName || uri != expectedUri)
			throw well_formed();
	}

	std::string Text() const
	{
		const auto& text = xml.data();
		if (!Children().empty() || !g_utf8_validate(text.data(), text.size(), nullptr) ||
				g_utf8_strlen(text.data(), text.size()) > 64)
			throw well_formed();
		return text;
	}
};

struct ProfileLifecycleHandler : OnvifRequestBase
{
	ProfileLifecycleHandler(const std::string& operation, const std::map<std::string, std::string>& ns,
			const std::shared_ptr<pt::ptree>& configs, const utility::media::MediaProfilesManager& manager, bool media2)
		: OnvifRequestBase(operation, auth::SECURITY_LEVELS::ACTUATE, ns, configs),
			manager_(manager), media2_(media2), prefix_(media2 ? "tr2:" : "trt:"),
			uri_(media2 ? SERVICE_URI::MEDIA2 : SERVICE_URI::MEDIA)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		const auto document = exns::to_ptree(request->content.string());
		auto fields = Operation(document).Children();
		if (fields.empty())
			throw well_formed();

		pt::ptree result;
		if (name() == "CreateProfile")
			result = Create(fields);
		else
		{
			if (fields.size() != 1)
				throw well_formed();
			fields.front().Require(media2_ ? "Token" : "ProfileToken", uri_);
			manager_.Delete(fields.front().Text());
		}
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		envelope.add_child("s:Body." + prefix_ + name() + "Response", result);
		pt::ptree output;
		output.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, output);
		utility::http::fillResponseWithHeaders(*response, xml.str());
	}

private:
	ProfileElement Operation(const pt::ptree& document) const
	{
		constexpr std::string_view soap = "http://www.w3.org/2003/05/soap-envelope";
		const auto roots = ProfileElement{document, {}, {}, {}}.Children();
		if (roots.size() != 1)
			throw well_formed();
		roots.front().Require("Envelope", soap);
		for (const auto& body : roots.front().Children())
			if (body.name == "Body")
			{
				body.Require("Body", soap);
				const auto operations = body.Children();
				if (operations.size() != 1)
					throw well_formed();
				operations.front().Require(name(), uri_);
				return operations.front();
			}
		throw well_formed();
	}

	pt::ptree Create(const std::vector<ProfileElement>& fields) const
	{
		fields.front().Require("Name", uri_);
		const auto profileName = fields.front().Text();
		pt::ptree result;
		if (!media2_)
		{
			if (fields.size() > 2)
				throw well_formed();
			std::optional<std::string> requested;
			if (fields.size() == 2)
			{
				fields[1].Require("Token", uri_);
				requested = fields[1].Text();
				if (requested->empty())
					throw well_formed();
			}
			const auto token = manager_.Create(profileName, {}, false, std::move(requested));
			auto& profile = result.add_child("trt:Profile", {});
			profile.put("<xmlattr>.token", token);
			profile.put("<xmlattr>.fixed", false);
			profile.put("tt:Name", profileName);
			return result;
		}

		std::vector<std::pair<std::string, std::string>> configurations;
		for (auto field = std::next(fields.begin()); field != fields.end(); ++field)
		{
			field->Require("Configuration", uri_);
			const auto reference = field->Children();
			if (reference.empty() || reference.size() > 2)
				throw well_formed();
			reference.front().Require("Type", uri_);
			const auto type = reference.front().Text();
			std::string token;
			if (reference.size() == 2)
			{
				reference[1].Require("Token", uri_);
				token = reference[1].Text();
			}
			if (type == "All")
				continue;
			if (token.empty())
				throw no_config();
			configurations.emplace_back(type, token);
		}
		try
		{
			result.put("tr2:Token", manager_.Create(profileName, configurations, true));
		}
		catch (const invalid_config_type&)
		{
			throw no_config();
		}
		return result;
	}

	const utility::media::MediaProfilesManager& manager_;
	bool media2_;
	std::string prefix_, uri_;
};
}

void AddProfileLifecycleHandlers(std::vector<HandlerSP>& handlers, const std::map<std::string, std::string>& ns,
		const std::shared_ptr<pt::ptree>& configs, const utility::media::MediaProfilesManager& manager, bool media2)
{
	for (const auto* operation : {"CreateProfile", "DeleteProfile"})
		handlers.push_back(std::make_shared<ProfileLifecycleHandler>(operation, ns, configs, manager, media2));
}

struct GetServiceCapabilitiesHandler : OnvifRequestBase
{
	GetServiceCapabilitiesHandler(const std::map<std::string, std::string>& ns,
			const std::shared_ptr<pt::ptree>& configs, const utility::media::MediaProfilesManager& manager)
		: OnvifRequestBase("GetServiceCapabilities", auth::SECURITY_LEVELS::PRE_AUTH, ns, configs), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request>) override
	{
		pt::ptree capabilities;
		capabilities.put("<xmlattr>.SnapshotUri", true);
		capabilities.put("trt:ProfileCapabilities.<xmlattr>.MaximumNumberOfProfiles", manager_.ProfileCapacity());
		capabilities.put("trt:StreamingCapabilities.<xmlattr>.RTPMulticast", false);
		capabilities.put("trt:StreamingCapabilities.<xmlattr>.RTP_RTSP_TCP", true);
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		envelope.add_child("s:Body.trt:GetServiceCapabilitiesResponse.trt:Capabilities", capabilities);
		pt::ptree document;
		document.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, document);
		utility::http::fillResponseWithHeaders(*response, xml.str());
	}

private:
	const utility::media::MediaProfilesManager& manager_;
};

struct GetAudioOutputsHandler : public OnvifRequestBase
{
	const utility::media::MediaProfilesManager& manager;
	GetAudioOutputsHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
												 const utility::media::MediaProfilesManager& profiles)
			: OnvifRequestBase(GetAudioOutputs, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), manager(profiles)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree aoutputs;
		for (const auto& [_, output] : manager.AudioOutputs())
		{
			pt::ptree entity;
			entity.put("<xmlattr>.token", output.get<std::string>("token"));
			aoutputs.add_child("trt:AudioOutputs", std::move(entity));
		}
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add_child("s:Body.trt:GetAudioOutputsResponse", aoutputs);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};



struct GetAudioSourcesHandler : public OnvifRequestBase
{
	GetAudioSourcesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
												 const std::shared_ptr<pt::ptree>& profiles_configs)
			: OnvifRequestBase(GetAudioSources, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs),
				profiles_configs_(profiles_configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree asources;

		for (const auto& [_, input] : profiles_configs_->get_child("AudioSources"))
		{
			pt::ptree source;
			source.put("<xmlattr>.token", input.get<std::string>("Token"));
			source.put("tt:Channels", 1);
			asources.add_child("trt:AudioSources", source);
		}

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add_child("s:Body.trt:GetAudioSourcesResponse", asources);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const std::shared_ptr<pt::ptree>& profiles_configs_;
};



struct ChannelConfigurationHandler : OnvifRequestBase
{
	ChannelConfigurationHandler(const std::string& operation, auth::SECURITY_LEVELS level,
															const std::map<std::string, std::string>& ns,
															const std::shared_ptr<pt::ptree>& config,
															utility::media::MediaProfilesManager& manager,
															std::string type, std::string element)
		: OnvifRequestBase(operation, level, ns, config), manager_(manager),
			type_(std::move(type)), element_(std::move(element))
	{
	}
	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree xml, result;
		pt::read_xml(request->content, xml);
		const auto path = "Envelope.Body." + name();
		const auto profileToken = exns::find_hierarchy(path + ".ProfileToken", xml);
		if (name().starts_with("Add"))
			manager_.AddConfiguration(profileToken, type_, exns::find_hierarchy(path + ".ConfigurationToken", xml));
		else if (name().starts_with("Remove"))
			manager_.RemoveConfiguration(profileToken, type_);
		else
		{
			const auto* profile = name().starts_with("GetCompatible") ? &manager_.GetProfileByToken(profileToken) : nullptr;
			const auto& tree = manager_.ReaderWriter()->ConfigsTree();
			const pt::ptree empty;
			for (const auto& [_, candidate] : tree.get_child(type_, empty))
			{
				const auto token = candidate.get<std::string>("token");
				if (profile && !manager_.Compatible(*profile, type_, token))
					continue;
				pt::ptree projection, configuration;
				projection.put("token", "");
				projection.put("fixed", false);
				projection.put("Name", "");
				projection.put(type_, token);
				fill_soap_media_profile(projection, configuration, manager_);
				auto& child = configuration.get_child("tt:" + element_ + "Configuration");
				child.put("tt:UseCount", manager_.GetUseCount(token, type_));
				result.add_child("trt:Configurations", child);
			}
		}
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		envelope.put_child("s:Body.trt:" + name() + "Response", result);
		pt::ptree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream output;
		pt::write_xml(output, root);
		utility::http::fillResponseWithHeaders(*response, output.str());
	}

private:
	utility::media::MediaProfilesManager& manager_;
	std::string type_, element_;
};

struct GetProfileHandler : public OnvifRequestBase
{
	GetProfileHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
										const utility::media::MediaProfilesManager& manager)
			: OnvifRequestBase(GetProfile, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree request_xml;
		std::istringstream is(request->content.string());
		pt::xml_parser::read_xml(is, request_xml);

		const auto token = exns::find_hierarchy("Envelope.Body.GetProfile.ProfileToken", request_xml);
		pt::ptree profile_node;
		fill_soap_media_profile(manager_.GetProfileByToken(token), profile_node, manager_);

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.put_child("s:Body.trt:GetProfileResponse.trt:Profile", profile_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const utility::media::MediaProfilesManager& manager_;
};

struct GetProfilesHandler : public OnvifRequestBase
{
	GetProfilesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
										 const utility::media::MediaProfilesManager& manager)
			: OnvifRequestBase(GetProfiles, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		auto profiles_config = manager_.ReaderWriter()->ConfigsTree().get_child("MediaProfiles");
		pt::ptree response_node;

		for (const auto& [key, tree] : profiles_config)
		{
			pt::ptree profile_node;
			fill_soap_media_profile(tree, profile_node, manager_);
			response_node.add_child("trt:Profiles", profile_node);
		}

		envelope_tree.put_child("s:Body.trt:GetProfilesResponse", response_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const utility::media::MediaProfilesManager& manager_;
};

struct GetVideoAnalyticsConfigurationsHandler : public OnvifRequestBase
{
	GetVideoAnalyticsConfigurationsHandler(const std::map<std::string, std::string>& xs,
																				 const std::shared_ptr<pt::ptree>& configs, const utility::media::MediaProfilesManager& mgr)
			: OnvifRequestBase(GetVideoAnalyticsConfigurations, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), manager(mgr)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.put("s:Body.trt:GetVideoAnalyticsConfigurationsResponse", "");
		for (const auto& [_, cfg] : manager.ReaderWriter()->ConfigsTree().get_child("Analytics"))
		{
			pt::ptree out;
			analytics::fillConfiguration(cfg, out, manager);
			envelope_tree.add_child("s:Body.trt:GetVideoAnalyticsConfigurationsResponse.trt:Configurations", out);
		}

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
	const utility::media::MediaProfilesManager& manager;
};

struct GetVideoSourceConfigurationHandler : public OnvifRequestBase
{
	GetVideoSourceConfigurationHandler(const std::map<std::string, std::string>& xs,
																		 const std::shared_ptr<pt::ptree>& configs,
																		 const std::shared_ptr<pt::ptree>& profiles_config)
			: OnvifRequestBase(GetVideoSourceConfiguration, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs),
				profiles_config_(profiles_config)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree request_xml;
		std::istringstream is(request->content.string());
		pt::xml_parser::read_xml(is, request_xml);

		// TODO: add way to search for child with full path like: "Envelope.Body.GetPr..."
		std::string requested_token;
		{
			auto envelope_node = exns::find("Envelope", request_xml);
			auto body_node = exns::find("Body", envelope_node->second);
			auto videosource_node = exns::find("GetVideoSourceConfiguration", body_node->second);
			auto profile_token = exns::find("ConfigurationToken", videosource_node->second);
			requested_token = profile_token->second.get_value<std::string>();
		}

		auto vs_config_list = profiles_config_->get_child("VideoSourceConfigurations");

		auto vs_config =
				std::find_if(vs_config_list.begin(), vs_config_list.end(), [requested_token](pt::ptree::value_type vs_obj) {
					return vs_obj.second.get<std::string>("token") == requested_token;
				});

		if (vs_config == vs_config_list.end())
			throw std::runtime_error("The requested configuration indicated with ConfigurationToken does not exist.");

		pt::ptree videosource_configuration_node;
		media::util::fill_soap_videosource_configuration(vs_config->second, videosource_configuration_node);

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add_child("s:Body.trt:GetVideoSourceConfigurationResponse.trt:Configuration",
														videosource_configuration_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const std::shared_ptr<pt::ptree>& profiles_config_;
};

struct GetVideoSourceConfigurationsHandler : public OnvifRequestBase
{
	GetVideoSourceConfigurationsHandler(const std::map<std::string, std::string>& xs,
																			const std::shared_ptr<pt::ptree>& configs,
																			const std::shared_ptr<pt::ptree>& profiles_config)
			: OnvifRequestBase(GetVideoSourceConfigurations, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs),
				profiles_config_(profiles_config)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto vs_config_list = profiles_config_->get_child("VideoSourceConfigurations");

		pt::ptree vs_configs_node;
		for (const auto& vs_config : vs_config_list)
		{
			pt::ptree vs_config_node;
			media::util::fill_soap_videosource_configuration(vs_config.second, vs_config_node);
			vs_configs_node.add_child("trt:Configurations", vs_config_node);
		}

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add_child("s:Body.trt:GetVideoSourceConfigurationsResponse", vs_configs_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const std::shared_ptr<pt::ptree>& profiles_config_;
};

struct GetVideoSourcesHandler : public OnvifRequestBase
{
	GetVideoSourcesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
												 const utility::media::MediaProfilesManager& manager)
			: OnvifRequestBase(GetVideoSources, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);

		pt::ptree response_node;
		auto append = [&](const pt::ptree& configured, const std::string& fps, const std::string& width,
											const std::string& height) {
			pt::ptree node;
			node.put("<xmlattr>.token", configured.get<std::string>("token"));
			node.put("tt:Framerate", configured.get<std::string>(fps));
			node.put("tt:Resolution.tt:Width", configured.get<std::string>(width));
			node.put("tt:Resolution.tt:Height", configured.get<std::string>(height));
			response_node.add_child("trt:VideoSources", node);
		};
		if (const auto* topology = manager_.Topology())
		{
			for (const auto& [_, channel] : topology->Channels())
				append(channel.get_child("videoSource"), "frameRate", "width", "height");
		}
		else
		{
			for (const auto& [_, source] : service_configs_->get_child(GetVideoSources))
				append(source, "Framerate", "Resolution.Width", "Resolution.Height");
		}

		envelope_tree.add_child("s:Body.trt:GetVideoSourcesResponse", response_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const utility::media::MediaProfilesManager& manager_;
};

struct GetSnapshotUriHandler : public OnvifRequestBase
{
private:
	const osrv::ServerConfigs& server_cfg_;
	const utility::media::MediaProfilesManager& profiles_mgr_;
	// const std::shared_ptr<pt::ptree>& profiles_cfg_;

public:
	GetSnapshotUriHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
												const utility::media::MediaProfilesManager& profiles_mgr, osrv::ServerConfigs& server_cfg)
			: OnvifRequestBase(GetSnapshotUri, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), server_cfg_(server_cfg),
				profiles_mgr_(profiles_mgr)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree request_xml;
		std::istringstream is(request->content.string());
		pt::xml_parser::read_xml(is, request_xml);

		std::string profileToken = exns::find_hierarchy("Envelope.Body.GetSnapshotUri.ProfileToken", request_xml);

		const auto& profile_config = profiles_mgr_.GetProfileByToken(profileToken);
		const auto& srcCfg =
				profile_config.get<std::string>(CONFIGURATION_ENUMERATION[CONFIGURATION_TYPE::VIDEOSOURCE], "");
		const auto& encCfg =
				profile_config.get<std::string>(CONFIGURATION_ENUMERATION[CONFIGURATION_TYPE::VIDEOENCODER], "");

		if (srcCfg.empty() || encCfg.empty())
			throw incomplete_configuration();

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.put(
				"s:Body.trt:GetSnapshotUriResponse.trt:MediaUri.tt:Uri",
				osrv::media2::util::generate_snapshot_url(server_cfg_)); // the file server is also running by the Media2 service
		envelope_tree.put("s:Body.trt:GetSnapshotUriResponse.trt:MediaUri.tt:InvalidAfterConnect", false);
		envelope_tree.put("s:Body.trt:GetSnapshotUriResponse.trt:MediaUri.tt:InvalidAfterReboot", false);
		envelope_tree.put("s:Body.trt:GetSnapshotUriResponse.trt:MediaUri.tt:Timeout", "PT0S");

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

struct GetStreamUriHandler : public OnvifRequestBase
{
	GetStreamUriHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
											osrv::ServerConfigs& server_cfg, const std::shared_ptr<pt::ptree>& profiles_cfg)
			: OnvifRequestBase(GetStreamUri, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), server_cfg_(server_cfg),
				profiles_cfg_(profiles_cfg)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		pt::ptree request_xml;
		std::istringstream is(request->content.string());
		pt::xml_parser::read_xml(is, request_xml);

		const auto& operation = StreamOperation(request_xml, "GetStreamUri");
		auto base = StreamAddress(server_cfg_, operation, false, HttpServer::IsSecure(request));

		std::string requested_token = exns::find_hierarchy("Envelope.Body.GetStreamUri.ProfileToken", request_xml);
		// logger_->Debug("Requested token to get URI: " + requested_token);

		auto profiles_config_list = profiles_cfg_->get_child("MediaProfiles");

		auto profile_config =
				std::ranges::find_if(profiles_config_list, [&requested_token](const pt::ptree::value_type& vs_obj) {
					return vs_obj.second.get<std::string>("token") == requested_token;
				});

		if (profile_config == profiles_config_list.end())
			throw osrv::no_such_profile();

		auto encoder_token = profile_config->second.get<std::string>(CONFIGURATION_ENUMERATION[CONFIGURATION_TYPE::VIDEOENCODER]);

		auto stream_configs_list = service_configs_->get_child("GetStreamUri");
		auto stream_config_it =
				std::ranges::find_if(stream_configs_list, [&encoder_token](const pt::ptree::value_type& el) {
					return el.second.get<std::string>("VideoEncoderToken") == encoder_token;
				});

		if (stream_config_it == stream_configs_list.end())
			throw std::runtime_error("Could not find a stream for the requested Media Profile.");

		pt::ptree response_node;

		auto rtsp_url = base + stream_config_it->second.get<std::string>("Uri");
		response_node.put("trt:MediaUri.tt:Uri", rtsp_url);
		response_node.put("trt:MediaUri.tt:InvalidAfterConnect",
											stream_config_it->second.get<std::string>("InvalidAfterConnect"));
		response_node.put("trt:MediaUri.tt:InvalidAfterReboot",
											stream_config_it->second.get<std::string>("InvalidAfterReboot"));
		response_node.put("trt:MediaUri.tt:Timeout", stream_config_it->second.get<std::string>("Timeout"));

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.put_child("s:Body.trt:GetStreamUriResponse", response_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}

private:
	const osrv::ServerConfigs& server_cfg_;
	const std::shared_ptr<pt::ptree>& profiles_cfg_;
};

} // namespace media

MediaService::MediaService(const std::string& service_uri, const std::string& service_name,
													 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)
{
	auto& manager = *srv->MediaProfilesManager();
	media::AddProfileLifecycleHandlers(requestHandlers_, xml_namespaces_, configs_ptree_, manager, false);
	requestHandlers_.push_back(
			std::make_shared<media::GetServiceCapabilitiesHandler>(xml_namespaces_, configs_ptree_, manager));
	auto add = [&](const std::string& operation, auth::SECURITY_LEVELS level, const std::string& type,
								 const std::string& element) {
		requestHandlers_.push_back(std::make_shared<media::ChannelConfigurationHandler>(
				operation, level, xml_namespaces_, configs_ptree_, manager, type, element));
	};
	using Level = auth::SECURITY_LEVELS;
	for (const auto& [type, element] : {std::pair{"VideoSource", "VideoSource"}, {"VideoEncoder", "VideoEncoder"},
																			{"Analytics", "VideoAnalytics"}, {"PTZ", "PTZ"}})
	{
		add(std::string("Add") + element + "Configuration", Level::ACTUATE, type, element);
		add(std::string("Remove") + element + "Configuration", Level::ACTUATE, type, element);
		if (std::string_view(type) != "PTZ")
			add(std::string("GetCompatible") + element + "Configurations", Level::READ_MEDIA, type, element);
	}
	add("GetVideoEncoderConfigurations", Level::READ_MEDIA, "VideoEncoder", "VideoEncoder");
	AddMetadataHandlers(requestHandlers_, xml_namespaces_, configs_ptree_, srv, false);
	AddAudioConfigurationHandlers(requestHandlers_, xml_namespaces_, configs_ptree_, manager, false);
	requestHandlers_.push_back(
			std::make_shared<media::GetAudioOutputsHandler>(xml_namespaces_, configs_ptree_, manager));
	requestHandlers_.push_back(
			std::make_shared<media::GetAudioSourcesHandler>(xml_namespaces_, configs_ptree_, srv->ProfilesConfig()));
	requestHandlers_.push_back(std::make_shared<media::GetProfileHandler>(xml_namespaces_, configs_ptree_,
																																				manager));
	requestHandlers_.push_back(std::make_shared<media::GetProfilesHandler>(xml_namespaces_, configs_ptree_,
																																				 manager));
	requestHandlers_.push_back(
			std::make_shared<media::GetVideoAnalyticsConfigurationsHandler>(xml_namespaces_, configs_ptree_, *srv->MediaProfilesManager()));
	requestHandlers_.push_back(std::make_shared<media::GetVideoSourceConfigurationHandler>(
			xml_namespaces_, configs_ptree_, srv->ProfilesConfig()));
	requestHandlers_.push_back(std::make_shared<media::GetVideoSourceConfigurationsHandler>(
			xml_namespaces_, configs_ptree_, srv->ProfilesConfig()));
	requestHandlers_.push_back(std::make_shared<media::GetVideoSourcesHandler>(
			xml_namespaces_, configs_ptree_, *srv->MediaProfilesManager()));
	requestHandlers_.push_back(std::make_shared<media::GetSnapshotUriHandler>(
			xml_namespaces_, configs_ptree_, *srv->MediaProfilesManager(), *srv->GetServerConfigs()));
	requestHandlers_.push_back(std::make_shared<media::GetStreamUriHandler>(
			xml_namespaces_, configs_ptree_, *srv->GetServerConfigs(), srv->ProfilesConfig()));
}
} // namespace osrv



void fill_soap_media_profile(const pt::ptree& profileConfigs, pt::ptree& profileOutNode,
														 const utility::media::MediaProfilesManager& media)
{
	const auto& profiles_cfg = media.ReaderWriter()->ConfigsTree();
	profileOutNode.put("<xmlattr>.token", profileConfigs.get<std::string>("token"));
	profileOutNode.put("<xmlattr>.fixed", profileConfigs.get<std::string>("fixed"));
	profileOutNode.put("tt:Name", profileConfigs.get<std::string>("Name"));

	pt::ptree emptyIfNoNode;
	// Videosource
	{
		const std::string vs_token = profileConfigs.get<std::string>("VideoSource", "");
		auto vs_configs_list = profiles_cfg.get_child("VideoSource", emptyIfNoNode);
		auto vs_config = std::ranges::find_if(vs_configs_list, [&vs_token](const pt::ptree::value_type& vs_obj) {
			return vs_obj.second.get<std::string>("token") == vs_token;
		});

		if (vs_config != vs_configs_list.end())
		{
			pt::ptree videosource_configuration;
			osrv::media::util::fill_soap_videosource_configuration(vs_config->second, videosource_configuration);
			profileOutNode.put_child("tt:VideoSourceConfiguration", videosource_configuration);
		}
	}

	// Audio source
	{
		const std::string as_token = profileConfigs.get<std::string>("AudioSource", "");

		if (!as_token.empty())
		{
			profileOutNode.put_child("tt:AudioSourceConfiguration",
					osrv::ForwardAudioConfigurationXml(media, "AudioSource", media.GetConfigByToken(as_token, "AudioSource"), false));
		}
	}

	// VideoEncoder
	{
		auto ve_configs_list = profiles_cfg.get_child("VideoEncoderConfigurations", emptyIfNoNode);
		std::string ve_token = profileConfigs.get<std::string>("VideoEncoder", "");
		auto ve_config = std::ranges::find_if(ve_configs_list, [&ve_token](const pt::ptree::value_type& ve_obj) {
			return ve_obj.second.get<std::string>("token") == ve_token;
		});

		if (ve_config != ve_configs_list.end())
		{
			profileOutNode.put("tt:VideoEncoderConfiguration.<xmlattr>.token", ve_config->second.get<std::string>("token"));
			profileOutNode.put("tt:VideoEncoderConfiguration.<xmlattr>.GuaranteedFrameRate",
												 ve_config->second.get<std::string>("GuaranteedFrameRate"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Name", ve_config->second.get<std::string>("Name"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:UseCount", ve_config->second.get<std::string>("UseCount"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Encoding", ve_config->second.get<std::string>("Encoding"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Resolution.tt:Width",
												 ve_config->second.get<std::string>("Resolution.Width"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Resolution.tt:Height",
												 ve_config->second.get<std::string>("Resolution.Height"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Quality", ve_config->second.get<std::string>("Quality"));

			// ratecontrol is optional
			if (auto ratecontrol_config_it = ve_config->second.find("RateControl");
					ratecontrol_config_it != ve_config->second.not_found())
			{
				profileOutNode.put("tt:VideoEncoderConfiguration.tt:RateControl.tt:FrameRateLimit",
													 ratecontrol_config_it->second.get<std::string>("FrameRateLimit"));
				profileOutNode.put("tt:VideoEncoderConfiguration.tt:RateControl.tt:EncodingInterval",
													 ratecontrol_config_it->second.get<std::string>("EncodingInterval"));
				profileOutNode.put("tt:VideoEncoderConfiguration.tt:RateControl.tt:BitrateLimit",
													 ratecontrol_config_it->second.get<std::string>("BitrateLimit"));
			}

			const auto& codec = ve_config->second.get<std::string>("Encoding");
			if ("H264" == codec)
			{
				// codecs info is optional
				auto h264_config_it = ve_config->second.find("H264");
				if (h264_config_it != ve_config->second.not_found())
				{
					profileOutNode.put("tt:VideoEncoderConfiguration.tt:H264.tt:GovLength",
														 h264_config_it->second.get<std::string>("GovLength"));
					profileOutNode.put("tt:VideoEncoderConfiguration.tt:H264.tt:H264Profile",
														 h264_config_it->second.get<std::string>("H264Profile"));
				}
			}
			else if ("MPEG4" == codec)
			{
				// TODO
			}

			// Multicast
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Multicast.tt:Address.tt:Type",
												 ve_config->second.get<std::string>("Multicast.Address.Type"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Multicast.tt:Address.tt:IPv4Address",
												 ve_config->second.get<std::string>("Multicast.Address.IPv4Address"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Multicast.tt:Port",
												 ve_config->second.get<std::string>("Multicast.Port"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Multicast.tt:TTL",
												 ve_config->second.get<std::string>("Multicast.TTL"));
			profileOutNode.put("tt:VideoEncoderConfiguration.tt:Multicast.tt:AutoStart",
												 ve_config->second.get<std::string>("Multicast.AutoStart"));

			profileOutNode.put("tt:VideoEncoderConfiguration.tt:SessionTimeout",
												 ve_config->second.get<std::string>("SessionTimeout"));
		}
	}

	// audio encoder
	{
		auto ae_token = profileConfigs.get<std::string>("AudioEncoder", "");
		if (!ae_token.empty())
		{
			profileOutNode.put_child("tt:AudioEncoderConfiguration",
					osrv::ForwardAudioConfigurationXml(media, "AudioEncoder", media.GetConfigByToken(ae_token, "AudioEncoder"), false));
		}
	}
	if (auto token = profileConfigs.get<std::string>("Analytics", ""); !token.empty())
		for (const auto& [_, configuration] : profiles_cfg.get_child("Analytics", emptyIfNoNode))
			if (configuration.get<std::string>("token") == token)
			{
				pt::ptree analytics;
				osrv::analytics::fillConfiguration(configuration, analytics, profiles_cfg);
				profileOutNode.add_child("tt:VideoAnalyticsConfiguration", analytics);
			}
	if (const auto token = profileConfigs.get<std::string>("PTZ", ""); !token.empty())
	{
		pt::ptree ptz;
		osrv::ptz::fillPtzConfig(media.GetConfigByToken(token, "PTZ"), ptz, media);
		profileOutNode.add_child("tt:PTZConfiguration", ptz);
	}
	if (auto token = profileConfigs.get<std::string>("Metadata", ""); !token.empty())
		for (const auto& [_, configuration] : profiles_cfg.get_child("Metadata", emptyIfNoNode))
			if (configuration.get<std::string>("token") == token)
				profileOutNode.add_child("tt:MetadataConfiguration",
																 osrv::metadata::ConfigurationXml(configuration, profiles_cfg));
	for (const std::string type : {"AudioOutput", "AudioDecoder"})
		if (auto token = profileConfigs.get<std::string>(type, ""); !token.empty())
			profileOutNode.put_child("tt:Extension.tt:" + type + "Configuration",
					osrv::AudioBackchannelConfigurationXml(media, type, media.GetConfigByToken(token, type)));

}

std::string osrv::media::util::generate_rtsp_url(const osrv::ServerConfigs& server_configs,
																								 const std::string& profile_stream_url)
{
	return server_configs.RtspAddress() + profile_stream_url;
}

void osrv::media::util::fill_soap_videosource_configuration(const pt::ptree& config_node, pt::ptree& videosource_node)
{
	videosource_node.put("<xmlattr>.token", config_node.get<std::string>("token"));
	videosource_node.put("tt:Name", config_node.get<std::string>("Name"));
	videosource_node.put("tt:UseCount", config_node.get<std::string>("UseCount"));
	videosource_node.put("<xmlattr>.ViewMode", config_node.get<std::string>("ViewMode"));
	videosource_node.put("tt:SourceToken", config_node.get<std::string>("SourceToken"));
	videosource_node.put("tt:Bounds.<xmlattr>.x", config_node.get<std::string>("Bounds.x"));
	videosource_node.put("tt:Bounds.<xmlattr>.y", config_node.get<std::string>("Bounds.y"));
	videosource_node.put("tt:Bounds.<xmlattr>.width", config_node.get<std::string>("Bounds.width"));
	videosource_node.put("tt:Bounds.<xmlattr>.height", config_node.get<std::string>("Bounds.height"));
}

void osrv::media::util::fill_analytics_configuration(pt::ptree& result)
{
	result.add("<xmlattr>.token", "analytics_token0");
	result.add("tt:Name", "Analytics0");
	result.add("tt:UseCount", 2);
	result.add("tt:AnalyticsEngineConfiguration", "");
	result.add("tt:RuleEngineConfiguration", "");
}
