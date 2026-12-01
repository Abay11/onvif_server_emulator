#include "audio_backchannel_handlers.h"

#include "../include/IOnvifServer.h"
#include "../onvif/OnvifRequest.h"
#include "../utility/AudioBackchannelFormats.h"
#include "../utility/ChannelTopology.h"
#include "../utility/ConfigValidation.h"
#include "../utility/HttpHelper.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/SoapHelper.h"
#include "../utility/XmlParser.h"

#include <algorithm>
#include <boost/property_tree/xml_parser.hpp>
#include <charconv>
#include <set>
#include <sstream>

namespace osrv
{
namespace pt = boost::property_tree;

pt::ptree AudioBackchannelConfigurationXml(const utility::media::MediaProfilesManager& manager, std::string_view type,
																					 const pt::ptree& config)
{
	const auto token = config.get<std::string>("token");
	pt::ptree xml;
	xml.put("<xmlattr>.token", token);
	xml.put("tt:Name", config.get<std::string>("Name"));
	xml.put("tt:UseCount", manager.GetUseCount(token, type));
	if (type == "AudioOutput")
	{
		xml.put("tt:OutputToken", config.get<std::string>("OutputToken"));
		xml.put("tt:OutputLevel", config.get<int>("OutputLevel"));
	}
	return xml;
}

pt::ptree ForwardAudioConfigurationXml(const utility::media::MediaProfilesManager& manager, std::string_view type,
		const pt::ptree& config, bool media2)
{
	const auto token = config.get<std::string>("token");
	pt::ptree xml;
	xml.put("<xmlattr>.token", token);
	xml.put("tt:Name", config.get<std::string>("Name"));
	xml.put("tt:UseCount", manager.GetUseCount(token, type));
	if (type == "AudioSource")
		xml.put("tt:SourceToken", config.get<std::string>("SourceToken"));
	else
	{
		const auto& format = utility::media::ResolveAudioFormat(config);
		xml.put("tt:Encoding", std::string(media2 ? format.media2Encoding : format.legacyEncoding));
		xml.put("tt:Bitrate", format.bitrate);
		xml.put("tt:SampleRate", format.sampleRate);
		if (!media2)
		{
			xml.put("tt:Multicast.tt:Address.tt:Type", "IPv4");
			xml.put("tt:Multicast.tt:Address.tt:IPv4Address", "0.0.0.0");
			xml.put("tt:Multicast.tt:Port", 0);
			xml.put("tt:Multicast.tt:TTL", 1);
			xml.put("tt:Multicast.tt:AutoStart", false);
			xml.put("tt:SessionTimeout", "PT60S");
		}
	}
	return xml;
}

namespace
{
using utility::media::BackchannelClockRate;
using utility::media::BackchannelFormats;
using utility::media::ChannelTopology;
using utility::media::MediaProfilesManager;

struct Fault
{
	const char* subcode;
	const char* detail;
};

constexpr Fault InvalidConfiguration{"InvalidArgVal", "ConfigModify"};
constexpr Fault Incompatible{"InvalidArgVal", "IncompatibleConfiguration"};

constexpr std::string_view SoapNamespace = "http://www.w3.org/2003/05/soap-envelope";
constexpr std::string_view TypesNamespace = "http://www.onvif.org/ver10/schema";

struct Element
{
	const pt::ptree* xml;
	std::map<std::string, std::string> namespaces;

	Element Child(std::string_view name, std::string_view uri) const
	{
		Element result{nullptr, {}};
		for (const auto& [key, value] : *xml)
		{
			if (exns::get_element_without_ns(key) != name)
				continue;
			if (result.xml)
				throw InvalidConfiguration;
			result = {&value, namespaces};
			if (auto attributes = value.get_child_optional("<xmlattr>"))
				for (const auto& [attribute, data] : *attributes)
					if (attribute == "xmlns" || attribute.starts_with("xmlns:"))
						result.namespaces[attribute == "xmlns" ? "" : attribute.substr(6)] = data.data();
			auto colon = key.find(':');
			auto binding = result.namespaces.find(colon == key.npos ? "" : key.substr(0, colon));
			if (binding == result.namespaces.end() || binding->second != uri)
				throw InvalidConfiguration;
		}
		return result;
	}
	Element Require(std::string_view name, std::string_view uri) const
	{
		auto child = Child(name, uri);
		if (!child.xml)
			throw InvalidConfiguration;
		return child;
	}
	std::string Text(bool preserveWhitespace = false) const
	{
		if (!xml)
			return {};
		for (const auto& [key, _] : *xml)
			if (key != "<xmlattr>")
				throw InvalidConfiguration;
		const auto& data = xml->data();
		if (preserveWhitespace)
			return data;
		const auto first = data.find_first_not_of(" \t\r\n");
		return first == std::string::npos ? "" : data.substr(first, data.find_last_not_of(" \t\r\n") - first + 1);
	}
	void CheckFields(std::initializer_list<std::string_view> order, bool allowExtensions = false) const
	{
		auto previous = order.begin();
		for (const auto& [key, _] : *xml)
		{
			if (key == "<xmlattr>")
				continue;
			const auto position = std::ranges::find(order, exns::get_element_without_ns(key));
			if (position == order.end() && allowExtensions)
			{
				previous = order.end();
				continue;
			}
			if (position == order.end() || position < previous)
				throw InvalidConfiguration;
			previous = position + 1;
		}
		if (xml->data().find_first_not_of(" \t\r\n") != std::string::npos)
			throw InvalidConfiguration;
	}
};

int Integer(std::string_view input)
{
	if (input.starts_with('+'))
		input.remove_prefix(1);
	int value;
	const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), value);
	if (error != std::errc{} || end != input.data() + input.size())
		throw InvalidConfiguration;
	return value;
}

bool Boolean(const std::string& value)
{
	if (value == "true" || value == "1")
		return true;
	if (value == "false" || value == "0")
		return false;
	throw InvalidConfiguration;
}

void CheckDisabledMulticast(const Element& multicast)
{
	multicast.CheckFields({"Address", "Port", "TTL", "AutoStart"});
	const auto address = multicast.Require("Address", TypesNamespace);
	address.CheckFields({"Type", "IPv4Address", "IPv6Address"});
	const auto type = address.Require("Type", TypesNamespace).Text();
	const auto ipv4 = address.Child("IPv4Address", TypesNamespace);
	const auto ipv6 = address.Child("IPv6Address", TypesNamespace);
	const auto disabled = (type == "IPv4" && ipv4.Text() == "0.0.0.0" && !ipv6.xml) ||
												(type == "IPv6" && ipv6.Text() == "::" && !ipv4.xml);
	const auto ttl = Integer(multicast.Require("TTL", TypesNamespace).Text());
	if (!disabled || Integer(multicast.Require("Port", TypesNamespace).Text()) != 0 ||
			ttl < 0 || ttl > 255 || Boolean(multicast.Require("AutoStart", TypesNamespace).Text()))
		throw InvalidConfiguration;
}

pt::ptree EncoderOptions(const std::set<std::string_view>& variants, bool media2, const std::string& prefix)
{
	struct Values
	{
		std::set<int> rates, bitrates;
	};
	std::map<std::string_view, Values> encodings;
	for (const auto& format : utility::media::ForwardAudioFormats)
		if (variants.contains(format.variant))
		{
			auto& values = encodings[media2 ? format.media2Encoding : format.legacyEncoding];
			values.rates.insert(format.sampleRate);
			values.bitrates.insert(format.bitrate);
		}
	pt::ptree result;
	auto& options = media2 ? result : result.add_child(prefix + "Options", {});
	for (const auto& [encoding, values] : encodings)
	{
		pt::ptree item;
		item.put("tt:Encoding", std::string(encoding));
		for (const auto bitrate : values.bitrates)
			item.add("tt:BitrateList.tt:Items", bitrate);
		for (const auto rate : values.rates)
			item.add("tt:SampleRateList.tt:Items", rate);
		options.add_child(media2 ? prefix + "Options" : "tt:Options", std::move(item));
	}
	return result;
}

pt::ptree DecoderOptions(bool media2, const std::string& prefix)
{
	pt::ptree result;
	if (media2)
	{
		for (const auto& format : BackchannelFormats)
		{
			pt::ptree options;
			options.put("tt:Encoding", format.encoding);
			options.put("tt:BitrateList.tt:Items", format.bitrate);
			options.put("tt:SampleRateList.tt:Items", BackchannelClockRate / 1000);
			result.add_child(prefix + "Options", std::move(options));
		}
		return result;
	}

	pt::ptree options;
	options.put("tt:G711DecOptions.tt:Bitrate.tt:Items", BackchannelFormats.front().bitrate);
	options.put("tt:G711DecOptions.tt:SampleRateRange.tt:Items", BackchannelClockRate / 1000);
	for (const auto& format : BackchannelFormats)
		if (format.g726Bits)
			options.add("tt:G726DecOptions.tt:Bitrate.tt:Items", format.bitrate);
	options.put("tt:G726DecOptions.tt:SampleRateRange.tt:Items", BackchannelClockRate / 1000);
	result.put_child(prefix + "Options", options);
	return result;
}

class Handler final : public OnvifRequestBase
{
public:
	Handler(const std::string& operation, const std::map<std::string, std::string>& ns,
					const std::shared_ptr<pt::ptree>& config, const MediaProfilesManager& manager, bool media2, std::string type)
			: OnvifRequestBase(operation,
												 operation.starts_with("Get") ? auth::SECURITY_LEVELS::READ_MEDIA
																											: auth::SECURITY_LEVELS::ACTUATE,
												 ns, config),
				manager_(manager), media2_(media2), type_(std::move(type)), prefix_(media2 ? "tr2:" : "trt:")
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto ns = ns_;
		ns["ter"] = "http://www.onvif.org/ver10/error";
		auto envelope = utility::soap::getEnvelopeTree(ns);
		bool fault = false;
		try
		{
			pt::ptree document;
			pt::read_xml(request->content, document, pt::xml_parser::no_comments);
			envelope.put_child("s:Body." + prefix_ + name() + "Response", Execute(document));
		}
		catch (const Fault& error)
		{
			fault = true;
			const bool unsupported = std::string_view(error.subcode) == "ActionNotSupported";
			envelope.put("s:Body.s:Fault.s:Code.s:Value", unsupported ? "s:Receiver" : "s:Sender");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", std::string("ter:") + error.subcode);
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Subcode.s:Value", std::string("ter:") + error.detail);
			envelope.put("s:Body.s:Fault.s:Reason.s:Text", error.detail);
			envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		}
		pt::ptree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		if (fault)
			utility::http::fillResponseWithHeaders(*response, xml.str(), utility::http::ClientErrorDefaultWriter);
		else
			utility::http::fillResponseWithHeaders(*response, xml.str());
	}

private:
	pt::ptree Execute(const pt::ptree& request) const
	{
		const auto& uri = media2_ ? SERVICE_URI::MEDIA2 : SERVICE_URI::MEDIA;
		const auto body = Element{&request, {}}.Require("Envelope", SoapNamespace).Require("Body", SoapNamespace);
		body.CheckFields({name()});
		const auto operation = body.Require(name(), uri);
		const bool output = type_ == "AudioOutput";
		const bool source = type_ == "AudioSource";
		const bool encoder = type_ == "AudioEncoder";
		const bool forward = source || encoder;
		const bool options = name().ends_with("Options");
		const bool set = name().starts_with("Set");
		const bool add = name().starts_with("Add");
		const bool remove = name().starts_with("Remove");
		const bool compatible = name().starts_with("GetCompatible");
		const bool single = !media2_ && name().ends_with("Configuration") && !set && !add && !remove;
		const pt::ptree empty;
		const auto& catalog = manager_.ReaderWriter()->ConfigsTree().get_child(type_, empty);

		if ((set || add || remove || options || single) && !media2_ && forward &&
				manager_.ReaderWriter()->ConfigsTree().get_child("AudioSources", empty).empty())
			throw Fault{"ActionNotSupported", "AudioNotSupported"};
		if ((set || add || remove || options || single) && !media2_ && !forward && catalog.empty())
			throw Fault{"ActionNotSupported", output ? "AudioOutputNotSupported" : "AudioDecodingNotSupported"};
		if (set)
		{
			operation.CheckFields(media2_ ? std::initializer_list<std::string_view>{"Configuration"}
																		: std::initializer_list<std::string_view>{"Configuration", "ForcePersistence"});
			const auto proposed = operation.Require("Configuration", uri);
			const auto id = proposed.xml->get<std::string>("<xmlattr>.token", "");
			const auto& current = manager_.GetConfigByToken(id, type_);
			if (forward)
			{
				SetForward(proposed, operation, uri, current, id, encoder);
				return {};
			}
			proposed.CheckFields(output ? std::initializer_list<std::string_view>{"Name", "UseCount", "OutputToken",
																																						"SendPrimacy", "OutputLevel"}
																	: std::initializer_list<std::string_view>{"Name", "UseCount"},
													 true);
			const auto displayName = proposed.Require("Name", TypesNamespace).Text(true);
			Integer(proposed.Require("UseCount", TypesNamespace).Text());
			if (!media2_)
			{
				const auto force = operation.Require("ForcePersistence", uri).Text();
				if (force != "true" && force != "false" && force != "1" && force != "0")
					throw InvalidConfiguration;
			}
			std::optional<int> level;
			if (output)
			{
				const auto target = proposed.Require("OutputToken", TypesNamespace).Text();
				const auto value = Integer(proposed.Require("OutputLevel", TypesNamespace).Text());
				if (target != current.get<std::string>("OutputToken") || value < ChannelTopology::AudioOutputLevelMin ||
						value > ChannelTopology::AudioOutputLevelMax || proposed.Child("SendPrimacy", TypesNamespace).xml)
					throw InvalidConfiguration;
				level = value;
			}
			try
			{
				manager_.SetAudioBackchannelConfiguration(type_, id, displayName, level);
			}
			catch (const utility::ConfigValidationError& validation)
			{
				if (validation.unavailable)
					throw;
				throw InvalidConfiguration;
			}
			return {};
		}
		if (add)
		{
			operation.CheckFields({"ProfileToken", "ConfigurationToken"});
			manager_.AddConfiguration(operation.Require("ProfileToken", uri).Text(), type_,
																operation.Require("ConfigurationToken", uri).Text());
			return {};
		}
		if (remove || compatible)
			operation.CheckFields({"ProfileToken"});
		else if (single)
			operation.CheckFields({"ConfigurationToken"});
		else if (options || media2_)
			operation.CheckFields({"ConfigurationToken", "ProfileToken"});
		else
			operation.CheckFields({});
		const auto profileElement = operation.Child("ProfileToken", uri);
		if (remove)
		{
			manager_.RemoveConfiguration(profileElement.Text(), type_);
			return {};
		}
		const auto tokenElement = operation.Child("ConfigurationToken", uri);
		const auto* profile =
				(profileElement.xml || compatible) ? &manager_.GetProfileByToken(profileElement.Text()) : nullptr;
		auto configurationToken = tokenElement.Text();
		if (!tokenElement.xml && options && encoder && profile)
			configurationToken = profile->get<std::string>(type_, "");
		const auto* exact = (tokenElement.xml || single || !configurationToken.empty())
				? &manager_.GetConfigByToken(configurationToken, type_) : nullptr;
		pt::ptree result, outputOptions;
		std::set<std::string_view> variants, owners;
		bool any = false;
		for (const auto& [_, config] : catalog)
		{
			if (exact && exact != &config)
				continue;
			if (profile && !manager_.Compatible(*profile, type_, config.get<std::string>("token")))
				continue;
			any = true;
			if (options && output)
				outputOptions.add("tt:OutputTokensAvailable", config.get<std::string>("OutputToken"));
			else if (options && encoder)
				variants.insert(utility::media::ResolveAudioFormat(config).variant);
			else if (options && source && manager_.Topology())
				owners.insert(manager_.Topology()->Owner(type_, config.get<std::string>("token")));
			else if (!options)
				result.add_child(prefix_ + (single ? "Configuration" : "Configurations"),
						forward ? ForwardAudioConfigurationXml(manager_, type_, config, media2_)
										: AudioBackchannelConfigurationXml(manager_, type_, config));
		}
		if (!any && options && profile)
		{
			if (media2_ || !forward)
				throw Incompatible;
			if (source)
				throw no_config();
		}
		if (options && encoder)
		{
			if (media2_ && !any)
				throw no_config();
			return EncoderOptions(variants, media2_, prefix_);
		}
		if (options && source)
		{
			const auto* topology = manager_.Topology();
			for (const auto& [_, input] : manager_.ReaderWriter()->ConfigsTree().get_child("AudioSources", empty))
			{
				const auto token = input.get<std::string>("Token");
				if (!topology || owners.contains(topology->Owner("AudioSources", token)))
					outputOptions.add("tt:InputTokensAvailable", token);
			}
			if (outputOptions.empty())
				throw no_config();
			result.put_child(prefix_ + "Options", outputOptions);
			return result;
		}
		if (!any && (options || exact))
			throw no_config();
		if (!options)
			return result;
		if (!output)
			return DecoderOptions(media2_, prefix_);
		outputOptions.put("tt:OutputLevelRange.tt:Min", ChannelTopology::AudioOutputLevelMin);
		outputOptions.put("tt:OutputLevelRange.tt:Max", ChannelTopology::AudioOutputLevelMax);
		result.put_child(prefix_ + "Options", outputOptions);
		return result;
	}

	void SetForward(const Element& proposed, const Element& operation, const std::string& uri,
			const pt::ptree& current, const std::string& token, bool encoder) const
	{
		using Fields = std::initializer_list<std::string_view>;
		proposed.CheckFields(!encoder ? Fields{"Name", "UseCount", "SourceToken"}
				: media2_ ? Fields{"Name", "UseCount", "Encoding", "Multicast", "Bitrate", "SampleRate"}
									: Fields{"Name", "UseCount", "Encoding", "Bitrate", "SampleRate", "Multicast", "SessionTimeout"});
		const auto displayName = proposed.Require("Name", TypesNamespace).Text(true);
		Integer(proposed.Require("UseCount", TypesNamespace).Text());
		if (!media2_)
			Boolean(operation.Require("ForcePersistence", uri).Text());
		std::optional<int> bitrate, sampleRate;
		std::optional<std::string> input;
		if (encoder)
		{
			const auto& format = utility::media::ResolveAudioFormat(current);
			const auto encoding = proposed.Require("Encoding", TypesNamespace).Text();
			bitrate = Integer(proposed.Require("Bitrate", TypesNamespace).Text());
			sampleRate = Integer(proposed.Require("SampleRate", TypesNamespace).Text());
			if (encoding != (media2_ ? format.media2Encoding : format.legacyEncoding) ||
					proposed.xml->get_child_optional("<xmlattr>.SecureStreamingProtocolAlgorithm"))
				throw InvalidConfiguration;
			const auto multicast = proposed.Child("Multicast", TypesNamespace);
			if (multicast.xml)
				CheckDisabledMulticast(multicast);
			else if (!media2_)
				throw InvalidConfiguration;
			if (!media2_)
			{
				const auto timeout = proposed.Require("SessionTimeout", TypesNamespace).Text();
				if (timeout != "PT60S" && timeout != "PT1M" && timeout != "PT1M0S")
					throw InvalidConfiguration;
			}
		}
		else
			input = proposed.Require("SourceToken", TypesNamespace).Text();
		try
		{
			manager_.SetForwardAudio(type_, token, displayName, input, bitrate, {}, sampleRate);
		}
		catch (const std::invalid_argument&)
		{
			throw InvalidConfiguration;
		}
	}

	const MediaProfilesManager& manager_;
	const bool media2_;
	const std::string type_, prefix_;
};
} // namespace

void AddAudioConfigurationHandlers(std::vector<std::shared_ptr<OnvifRequestBase>>& handlers,
																 const std::map<std::string, std::string>& namespaces,
																 const std::shared_ptr<pt::ptree>& serviceConfig, const MediaProfilesManager& manager,
																 bool media2)
{
	for (const std::string type : {"AudioSource", "AudioEncoder", "AudioOutput", "AudioDecoder"})
	{
		auto add = [&](const std::string& operation) {
			handlers.push_back(std::make_shared<Handler>(operation, namespaces, serviceConfig, manager, media2, type));
		};
		add("Get" + type + "Configurations");
		add("Get" + type + "ConfigurationOptions");
		add("Set" + type + "Configuration");
		if (!media2)
		{
			add("Get" + type + "Configuration");
			add("GetCompatible" + type + "Configurations");
			add("Add" + type + "Configuration");
			add("Remove" + type + "Configuration");
		}
	}
}
} // namespace osrv
