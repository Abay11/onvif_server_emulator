#include "../utility/VideoEncoding.h"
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
#include <boost/algorithm/string/trim.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <set>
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
static const std::string GetVideoSourceConfigurationOptions = "GetVideoSourceConfigurationOptions";
static const std::string SetVideoSourceConfiguration = "SetVideoSourceConfiguration";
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

ProfileElement Operation(const pt::ptree& document, std::string_view name, std::string_view uri)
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
			operations.front().Require(name, uri);
			return operations.front();
		}
	throw well_formed();
}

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
		auto fields = Operation(document, name(), uri_).Children();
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

namespace
{
constexpr auto VideoCatalog = "VideoEncoder";
constexpr auto VideoOptionsOperation = "GetVideoEncoderConfigurationOptions";
constexpr auto VideoSetOperation = "SetVideoEncoderConfiguration";
constexpr auto TypesNamespace = "http://www.onvif.org/ver10/schema";

pt::ptree VideoEncoderXml(const utility::media::MediaProfilesManager& manager, const std::string& token, bool media2)
{
	const auto& config = manager.GetConfigByToken(token, media2 ? VideoCatalog : "VideoEncoderConfigurations");
	pt::ptree xml;
	osrv::media2::util::fill_video_encoder(config, xml);
	xml.put("tt:UseCount", manager.GetUseCount(token, VideoCatalog));
	if (!media2)
	{
		const auto type = config.get<std::string>("Multicast.Address.Type");
		xml.put("tt:Multicast.tt:Address.tt:Type", type);
		const std::string address = type == "IPv6" ? "IPv6Address" : "IPv4Address";
		xml.put("tt:Multicast.tt:Address.tt:" + address, config.get<std::string>("Multicast.Address." + address));
		xml.put("tt:Multicast.tt:Port", config.get<int>("Multicast.Port"));
		xml.put("tt:Multicast.tt:TTL", config.get<int>("Multicast.TTL"));
		xml.put("tt:Multicast.tt:AutoStart", config.get<bool>("Multicast.AutoStart"));
		xml.put("tt:SessionTimeout", config.get<std::string>("SessionTimeout"));
	}
	return xml;
}

void PutRange(pt::ptree& xml, const std::string& path, auto min, auto max)
{
	xml.put(path + ".tt:Min", min);
	xml.put(path + ".tt:Max", max);
}

struct VideoFault
{
	const char* detail;
};

constexpr VideoFault ConfigModify{"ConfigModify"};
constexpr VideoFault VideoIncompatible{"IncompatibleConfiguration"};

bool SameVideoSetting(const ProfileElement& field, const pt::ptree& expected)
{
	if (field.uri != TypesNamespace)
		return false;
	if (const auto attributes = field.xml.get_child_optional("<xmlattr>"))
		for (const auto& [key, _] : *attributes)
			if (key != "xmlns" && !key.starts_with("xmlns:"))
				return false;

	const auto fields = field.Children();
	if (fields.size() != expected.size())
		return false;
	if (!fields.empty())
		return std::ranges::equal(fields, expected, [](const auto& actual, const auto& value) {
			return "tt:" + actual.name == value.first && SameVideoSetting(actual, value.second);
		});
	if (field.name == "AutoStart")
		return field.xml.get_value_optional<bool>() == expected.get_value_optional<bool>();
	if (field.name == "Quality")
		return field.xml.get_value_optional<float>() == expected.get_value_optional<float>();
	if (field.name == "UseCount" || field.name == "Width" || field.name == "Height" ||
			field.name == "Port" || field.name == "TTL" || field.name == "EncodingInterval" || field.name == "BitrateLimit")
		return field.xml.get_value_optional<int>() == expected.get_value_optional<int>();
	if (field.name == "FrameRateLimit")
		return field.xml.get_value_optional<double>() == expected.get_value_optional<double>();
	return field.xml.data() == expected.data();
}

template <typename T>
T VideoValue(const pt::ptree& parent, const char* name)
{
	const auto field = exns::find(name, parent);
	if (field != parent.not_found())
		if (const auto value = field->second.get_value_optional<T>())
			return *value;
	throw ConfigModify;
}

struct VideoEncoderHandler : OnvifRequestBase
{
	VideoEncoderHandler(const std::string& operation, const std::map<std::string, std::string>& ns,
			const std::shared_ptr<pt::ptree>& config, const utility::media::MediaProfilesManager& manager, bool media2)
		: OnvifRequestBase(operation, operation == VideoSetOperation ? auth::SECURITY_LEVELS::ACTUATE :
				auth::SECURITY_LEVELS::READ_MEDIA, ns, config),
			manager_(manager), media2_(media2), prefix_(media2 ? "tr2:" : "trt:"),
			uri_(media2 ? SERVICE_URI::MEDIA2 : SERVICE_URI::MEDIA)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		const auto document = exns::to_ptree(request->content.string());
		const auto fields = Operation(document, name(), uri_).Children();
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		auto writer = utility::http::NoErrorDefaultWriter;
		try
		{
			pt::ptree result;
			if (name() == VideoSetOperation)
				CheckUpdate(fields);
			else
				result = Read(fields);
			envelope.add_child("s:Body." + prefix_ + name() + "Response", result);
		}
		catch (const VideoFault& fault)
		{
			envelope.put("<xmlattr>.xmlns:ter", "http://www.onvif.org/ver10/error");
			envelope.put("s:Body.s:Fault.s:Code.s:Value", "s:Sender");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", "ter:InvalidArgVal");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Subcode.s:Value", std::string("ter:") + fault.detail);
			envelope.put("s:Body.s:Fault.s:Reason.s:Text", fault.detail);
			envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
			writer = utility::http::ClientErrorDefaultWriter;
		}
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(), writer);
	}

private:
	pt::ptree Read(const std::vector<ProfileElement>& fields) const
	{
		const bool options = name() == VideoOptionsOperation;
		const bool singular = name() == "GetVideoEncoderConfiguration";
		const bool compatible = name() == "GetCompatibleVideoEncoderConfigurations";
		const pt::ptree* profile = nullptr;
		std::optional<std::string> token;
		bool profileSeen = false;
		for (const auto& field : fields)
		{
			if ((media2_ || options || compatible) && field.name == "ProfileToken" && !profileSeen)
			{
				field.Require("ProfileToken", uri_);
				profile = &manager_.GetProfileByToken(field.Text());
				profileSeen = true;
			}
			else if ((media2_ || options || singular) && !token && !profileSeen)
			{
				field.Require("ConfigurationToken", uri_);
				token = field.Text();
			}
			else
				throw well_formed();
		}
		if ((singular && !token) || (compatible && !profile))
			throw well_formed();

		std::vector<const pt::ptree*> selected;
		if (token)
		{
			const auto& config = manager_.GetConfigByToken(*token, VideoCatalog);
			if (profile && !manager_.Compatible(*profile, VideoCatalog, *token))
			{
				if (media2_ && options)
					throw VideoIncompatible;
				throw no_config();
			}
			selected.push_back(&config);
		}
		else
		{
			const auto attached = profile && options ? profile->get<std::string>(VideoCatalog, "") : "";
			for (const auto& [_, config] : manager_.ReaderWriter()->ConfigsTree().get_child(VideoCatalog))
			{
				const auto candidate = config.get<std::string>("token");
				if ((!profile || manager_.Compatible(*profile, VideoCatalog, candidate)) &&
						(attached.empty() || attached == candidate))
					selected.push_back(&config);
			}
		}

		if (options)
			return Options(selected);
		pt::ptree result;
		for (const auto* config : selected)
			result.add_child(prefix_ + (singular ? "Configuration" : "Configurations"),
					VideoEncoderXml(manager_, config->get<std::string>("token"), media2_));
		return result;
	}

	pt::ptree Options(const std::vector<const pt::ptree*>& selected) const
	{
		if (selected.empty())
			throw no_config();
		pt::ptree result;
		std::vector<utility::media::JpegSettings> settings;
		for (const auto* config : selected)
		{
			const auto current = utility::media::ReadJpegSettings(*config);
			if (std::ranges::find(settings, current) == settings.end())
				settings.push_back(current);
		}
		if (media2_)
		{
			for (const auto& video : settings)
			{
				auto& option = result.add_child("tr2:Options", {});
				option.put("<xmlattr>.FrameRatesSupported", video.frameRate);
				option.put("tt:Encoding", utility::media::VideoEncoding);
				PutRange(option, "tt:QualityRange", video.quality, video.quality);
				option.put("tt:ResolutionsAvailable.tt:Width", video.width);
				option.put("tt:ResolutionsAvailable.tt:Height", video.height);
				// Media2 requires this range even when there is no selectable bitrate.
				PutRange(option, "tt:BitrateRange", 0, 0);
			}
			return result;
		}
		auto& option = result.add_child("trt:Options", {});
		const auto [lowQuality, highQuality] = std::ranges::minmax_element(settings, {},
				&utility::media::JpegSettings::quality);
		PutRange(option, "tt:QualityRange", static_cast<int>(std::lround(lowQuality->quality)),
				static_cast<int>(std::lround(highQuality->quality)));
		auto& jpeg = option.add_child("tt:JPEG", {});
		std::set<std::pair<int, int>> dimensions;
		for (const auto& video : settings)
			if (dimensions.emplace(video.width, video.height).second)
			{
				auto& resolution = jpeg.add_child("tt:ResolutionsAvailable", {});
				resolution.put("tt:Width", video.width);
				resolution.put("tt:Height", video.height);
			}
		const auto [lowRate, highRate] = std::ranges::minmax_element(settings, {}, &utility::media::JpegSettings::frameRate);
		PutRange(jpeg, "tt:FrameRateRange", lowRate->frameRate, highRate->frameRate);
		PutRange(jpeg, "tt:EncodingIntervalRange", 1, 1);
		return result;
	}

	void CheckUpdate(const std::vector<ProfileElement>& fields) const
	{
		if (fields.size() != (media2_ ? 1u : 2u))
			throw well_formed();
		const auto& configuration = fields.front();
		configuration.Require("Configuration", uri_);
		if (!media2_)
		{
			fields[1].Require("ForcePersistence", uri_);
			if (!fields[1].Children().empty() || !fields[1].xml.get_value_optional<bool>())
				throw well_formed();
		}
		const auto token = configuration.xml.get("<xmlattr>.token", std::string{});
		const auto& config = manager_.GetConfigByToken(token, VideoCatalog);
		auto settings = utility::media::ReadJpegSettings(config);
		auto expected = VideoEncoderXml(manager_, token, media2_);
		expected.erase("<xmlattr>");
		if (const auto attributes = configuration.xml.get_child_optional("<xmlattr>"))
			for (const auto& [key, _] : *attributes)
				if (key != "token" && key != "xmlns" && !key.starts_with("xmlns:"))
					throw ConfigModify;

		auto next = expected.begin();
		bool rateSeen = false;
		for (const auto& child : configuration.Children())
		{
			if (child.name == "RateControl" && !rateSeen && next != expected.end() &&
					next->first == (media2_ ? "tt:Quality" : "tt:Multicast"))
			{
				const auto frameRate = media2_ ? VideoValue<double>(child.xml, "FrameRateLimit") :
						VideoValue<int>(child.xml, "FrameRateLimit");
				if (!utility::media::IsJpegFrameRate(frameRate))
					throw ConfigModify;

				pt::ptree rate;
				rate.put("tt:FrameRateLimit", frameRate);
				if (!media2_)
					rate.put("tt:EncodingInterval", 1);
				// Accept the bitrate hint. A JPEG stream has no configurable bitrate limit.
				rate.put("tt:BitrateLimit", VideoValue<int>(child.xml, "BitrateLimit"));
				if (!SameVideoSetting(child, rate))
					throw ConfigModify;
				settings.frameRate = static_cast<int>(frameRate);
				rateSeen = true;
				continue;
			}
			if (next == expected.end() || next->first != "tt:" + child.name)
				throw ConfigModify;
			auto& field = next->second;
			if (child.name == "Resolution")
			{
				settings.width = VideoValue<int>(child.xml, "Width");
				settings.height = VideoValue<int>(child.xml, "Height");
				if (!utility::media::IsRtpJpegDimension(settings.width) ||
						!utility::media::IsRtpJpegDimension(settings.height))
					throw ConfigModify;
				field.put("tt:Width", settings.width);
				field.put("tt:Height", settings.height);
			}
			else if (child.name == "Quality")
			{
				const auto quality = child.xml.get_value_optional<float>();
				if (!quality || !utility::media::IsJpegQuality(*quality))
					throw ConfigModify;
				field.put_value(*quality);
				if (*quality != static_cast<float>(settings.quality))
					settings.quality = utility::media::JpegQuality(*quality) / 10.;
			}
			else if (child.name == "UseCount")
			{
				// UseCount is read-only and derived from profile associations.
				field.put_value(child.xml.get_value_optional<int>().value_or(-1));
			}
			if (!SameVideoSetting(child, field))
				throw ConfigModify;
			++next;
		}
		if (next != expected.end())
			throw ConfigModify;
		manager_.SetVideoEncoder(token, settings);
	}

	const utility::media::MediaProfilesManager& manager_;
	bool media2_;
	std::string prefix_, uri_;
};
} // namespace

void AddVideoEncoderHandlers(std::vector<HandlerSP>& handlers, const std::map<std::string, std::string>& ns,
		const std::shared_ptr<pt::ptree>& config, const utility::media::MediaProfilesManager& manager, bool media2)
{
	for (const auto* operation : {"GetVideoEncoderConfigurations", VideoOptionsOperation, VideoSetOperation})
		handlers.push_back(std::make_shared<VideoEncoderHandler>(operation, ns, config, manager, media2));
	if (!media2)
		for (const auto* operation : {"GetVideoEncoderConfiguration", "GetCompatibleVideoEncoderConfigurations"})
			handlers.push_back(std::make_shared<VideoEncoderHandler>(operation, ns, config, manager, false));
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

struct VideoSourceConfigurationReadHandler : OnvifRequestBase
{
	VideoSourceConfigurationReadHandler(const std::string& operation, const std::map<std::string, std::string>& xs,
			const std::shared_ptr<pt::ptree>& configs, const utility::media::MediaProfilesManager& manager)
			: OnvifRequestBase(operation, auth::SECURITY_LEVELS::READ_MEDIA, xs, configs), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		const auto document = exns::to_ptree(request->content.string());
		const auto fields = Operation(document, name(), SERVICE_URI::MEDIA).Children();
		pt::ptree result;
		if (name() == GetVideoSourceConfiguration)
		{
			if (fields.size() != 1)
				throw well_formed();
			fields.front().Require("ConfigurationToken", SERVICE_URI::MEDIA);
			const auto token = fields.front().Text();
			result.add_child("trt:Configuration", Serialize(manager_.GetConfigByToken(token, Catalog)));
		}
		else
		{
			if (!fields.empty())
				throw well_formed();
			const pt::ptree empty;
			const auto& catalog = manager_.ReaderWriter()->ConfigsTree().get_child(Catalog, empty);
			for (const auto& [_, configuration] : catalog)
				result.add_child("trt:Configurations", Serialize(configuration));
		}

		auto envelope = utility::soap::getEnvelopeTree(ns_);
		envelope.add_child("s:Body.trt:" + name() + "Response", result);
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str());
	}

private:
	pt::ptree Serialize(const pt::ptree& configuration) const
	{
		pt::ptree xml;
		util::fill_soap_videosource_configuration(configuration, xml);
		xml.put("tt:UseCount", manager_.GetUseCount(configuration.get<std::string>("token"), Catalog));
		return xml;
	}

	static constexpr auto Catalog = "VideoSource";
	const utility::media::MediaProfilesManager& manager_;
};

namespace
{
constexpr auto VideoSourceCatalog = "VideoSource";
constexpr std::array BoundsAttributes{"x", "y", "width", "height"};
constexpr std::array BoundsRanges{"XRange", "YRange", "WidthRange", "HeightRange"};

struct VideoSourceSettingsHandler : OnvifRequestBase
{
	VideoSourceSettingsHandler(const std::string& operation, const std::map<std::string, std::string>& ns,
			const std::shared_ptr<pt::ptree>& configs, const utility::media::MediaProfilesManager& manager)
		: OnvifRequestBase(operation, operation == SetVideoSourceConfiguration ? auth::SECURITY_LEVELS::ACTUATE :
				auth::SECURITY_LEVELS::READ_MEDIA, ns, configs), manager_(manager)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		namespace soap = utility::soap;
		auto envelope = soap::getEnvelopeTree(ns_);
		auto& body = envelope.put_child("s:Body", {});
		auto writer = utility::http::NoErrorDefaultWriter;
		try
		{
			std::istringstream xml(request->content.string());
			pt::ptree document;
			pt::read_xml(xml, document, pt::xml_parser::no_comments);
			soap::ArgumentReader arguments(soap::ReadOperation(document, name(), SERVICE_URI::MEDIA));
			pt::ptree result;
			if (name() == SetVideoSourceConfiguration)
				Set(arguments);
			else
				result.add_child("trt:Options", Options(arguments));
			body.add_child("trt:" + name() + "Response", result);
		}
		catch (soap::RequestFault fault)
		{
			soap::AddRequestFault(body, fault);
			writer = utility::http::ClientErrorDefaultWriter;
		}
		catch (const VideoFault& fault)
		{
			soap::AddFault(body, "s:Sender", "ter:InvalidArgVal", std::string("ter:") + fault.detail, fault.detail);
			writer = utility::http::ClientErrorDefaultWriter;
		}
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(), writer);
	}

private:
	pt::ptree Options(utility::soap::ArgumentReader& arguments) const
	{
		const auto& ns = SERVICE_URI::MEDIA;
		const auto configurationToken = arguments.Optional("ConfigurationToken", ns);
		const auto profileToken = arguments.Optional("ProfileToken", ns);
		arguments.Finish();

		const auto* profile = profileToken ? &manager_.GetProfileByToken(profileToken->Text(64)) : nullptr;
		const auto attached = profile ? profile->get("VideoSource", std::string{}) : std::string{};
		std::vector<const pt::ptree*> selected;
		if (configurationToken || !attached.empty())
		{
			const auto token = configurationToken ? configurationToken->Text(64) : attached;
			const auto& configuration = manager_.GetConfigByToken(token, VideoSourceCatalog);
			if (profile && !manager_.Compatible(*profile, VideoSourceCatalog, token))
				throw VideoIncompatible;
			selected.push_back(&configuration);
		}
		else
		{
			const pt::ptree empty;
			for (const auto& [_, configuration] : manager_.ReaderWriter()->ConfigsTree().get_child(VideoSourceCatalog, empty))
				if (!profile || manager_.Compatible(*profile, VideoSourceCatalog, configuration.get<std::string>("token")))
					selected.push_back(&configuration);
		}
		if (selected.empty())
			throw no_config();

		std::set<std::string> sourceTokens;
		std::array<int, BoundsAttributes.size()> minimum{}, maximum{};
		for (const auto* configuration : selected)
		{
			const auto& bounds = configuration->get_child("Bounds");
			for (std::size_t i = 0; i < BoundsAttributes.size(); ++i)
			{
				const auto value = bounds.get<int>(BoundsAttributes[i]);
				minimum[i] = configuration == selected.front() ? value : std::min(minimum[i], value);
				maximum[i] = configuration == selected.front() ? value : std::max(maximum[i], value);
			}
			sourceTokens.insert(configuration->get<std::string>("SourceToken"));
		}
		pt::ptree result;
		for (std::size_t i = 0; i < BoundsRanges.size(); ++i)
			PutRange(result, std::string("tt:BoundsRange.tt:") + BoundsRanges[i], minimum[i], maximum[i]);
		for (const auto& sourceToken : sourceTokens)
			result.add("tt:VideoSourceTokensAvailable", sourceToken);
		return result;
	}

	void Set(utility::soap::ArgumentReader& arguments) const
	{
		namespace soap = utility::soap;
		auto configuration = arguments.Required("Configuration", SERVICE_URI::MEDIA);
		const auto persistence = boost::trim_copy(arguments.Required("ForcePersistence", SERVICE_URI::MEDIA).Text());
		arguments.Finish();
		if (persistence != "true" && persistence != "false" && persistence != "1" && persistence != "0")
			throw soap::RequestFault::InvalidArgs;

		configuration.Contents(true);
		const auto token = configuration.Node().get_optional<std::string>("<xmlattr>.token");
		if (!token || !g_utf8_validate(token->data(), token->size(), nullptr) ||
				g_utf8_strlen(token->data(), token->size()) > 64)
			throw soap::RequestFault::InvalidArgs;
		const auto& current = manager_.GetConfigByToken(*token, VideoSourceCatalog);
		for (const auto& [key, value] : configuration.Node().get_child("<xmlattr>"))
		{
			if (key == "token" || key == "xmlns" || key.starts_with("xmlns:"))
				continue;
			if (key != "ViewMode" || value.data() != current.get<std::string>("ViewMode"))
				throw ConfigModify;
		}
		const auto displayName = configuration.Required("Name", TypesNamespace).Text(64);
		const auto count = configuration.Required("UseCount", TypesNamespace);
		count.Text();
		if (!count.Node().get_value_optional<int>())
			throw soap::RequestFault::InvalidArgs;
		const auto source = configuration.Required("SourceToken", TypesNamespace).Text(64);
		const auto bounds = configuration.Required("Bounds", TypesNamespace);
		bounds.Contents(true);
		bounds.Finish();
		if (configuration.Optional("Extension", TypesNamespace))
			throw ConfigModify;
		configuration.Finish();
		if (source != current.get<std::string>("SourceToken"))
			throw ConfigModify;
		for (const auto* key : BoundsAttributes)
		{
			const auto proposed = bounds.Node().get_optional<int>(std::string("<xmlattr>.") + key);
			if (!proposed)
				throw soap::RequestFault::InvalidArgs;
			if (*proposed != current.get_child("Bounds").get<int>(key))
				throw ConfigModify;
		}
		for (const auto& [key, _] : bounds.Node().get_child("<xmlattr>"))
			if (key != "xmlns" && !key.starts_with("xmlns:") && std::ranges::find(BoundsAttributes, key) == BoundsAttributes.end())
				throw soap::RequestFault::InvalidArgs;
		manager_.RenameVideoSourceConfiguration(*token, displayName);
	}

	const utility::media::MediaProfilesManager& manager_;
};
} // namespace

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
		if (std::string_view(type) != "PTZ" && std::string_view(type) != "VideoEncoder")
			add(std::string("GetCompatible") + element + "Configurations", Level::READ_MEDIA, type, element);
	}
	media::AddVideoEncoderHandlers(requestHandlers_, xml_namespaces_, configs_ptree_, manager, false);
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
	for (const auto& operation : {GetVideoSourceConfiguration, GetVideoSourceConfigurations})
		requestHandlers_.push_back(std::make_shared<media::VideoSourceConfigurationReadHandler>(
				operation, xml_namespaces_, configs_ptree_, manager));
	for (const auto& operation : {GetVideoSourceConfigurationOptions, SetVideoSourceConfiguration})
		requestHandlers_.push_back(std::make_shared<media::VideoSourceSettingsHandler>(
				operation, xml_namespaces_, configs_ptree_, manager));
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

	if (const auto token = profileConfigs.get<std::string>("VideoEncoder", ""); !token.empty())
		profileOutNode.put_child("tt:VideoEncoderConfiguration", osrv::media::VideoEncoderXml(media, token, false));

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
