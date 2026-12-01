#include "analytics_service.h"

#include "../Logger.h"
#include "../Server.h"

#include "../onvif/OnvifRequest.h"
#include "../onvif_services/device_service.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/AnalyticsRules.h"

#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"
#include "../utility/XmlParser.h"

#include <algorithm>
#include <boost/algorithm/string/trim.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <charconv>
#include <cmath>
#include <set>

namespace pt = boost::property_tree;

const std::string GetServiceCapabilities = "GetServiceCapabilities";

namespace osrv
{

namespace analytics
{

void addSimpleItem(pt::ptree& parameters, const std::string& name, const std::string& value)
{
	pt::ptree item;
	item.put("<xmlattr>.Name", name);
	item.put("<xmlattr>.Value", value);
	parameters.add_child("tt:SimpleItem", item);
}

void fillInstalledModules(const pt::ptree& configuration, pt::ptree& out, std::string_view element)
{
	const pt::ptree empty;
	for (const auto& [_, node] : configuration.get_child("analyticsModules", empty))
	{
		pt::ptree moduleNode;
		moduleNode.put("<xmlattr>.Name", node.get<std::string>("Name"));
		moduleNode.put("<xmlattr>.Type", node.get<std::string>("Type"));
		auto& parameters = moduleNode.add_child("tt:Parameters", {});
		for (const auto& [name, value] : node.get_child("Parameters", empty))
			addSimpleItem(parameters, name, value.data());
		out.add_child(std::string(element), moduleNode);
	}
	for (const auto& module : scene::Modules())
	{
		if (!utility::AnalyticsRules::SupportsModule(configuration, module.name, true))
			continue;
		auto xml = scene::ModuleXml(module.name);
		const auto& settings = configuration.get_child(scene::TrackerSettingsKey, empty);
		for (const auto& parameter : module.parameters)
			addSimpleItem(xml.get_child("tt:Parameters"), parameter.name,
										settings.get<std::string>(parameter.name, parameter.default_value));
		out.add_child(std::string(element), xml);
	}
}

pt::ptree supportedModules(const pt::ptree& configuration)
{
	pt::ptree result;
	for (const auto& module : scene::Modules())
	{
		if (!utility::AnalyticsRules::SupportsModule(configuration, module.name))
			continue;
		pt::ptree description;
		description.put("<xmlattr>.Name", module.type);
		description.put("<xmlattr>.xmlns:osrv", scene::ModuleNamespace);
		description.put("<xmlattr>.fixed", true);
		description.put("<xmlattr>.maxInstances", 1);
		auto& parameters = description.add_child("tt:Parameters", {});
		for (const auto& parameter : module.parameters)
		{
			pt::ptree item;
			item.put("<xmlattr>.xmlns:xs", "http://www.w3.org/2001/XMLSchema");
			item.put("<xmlattr>.Name", parameter.name);
			item.put("<xmlattr>.Type", parameter.type);
			parameters.add_child("tt:SimpleItemDescription", item);
		}
		result.add_child("tt:AnalyticsModuleDescription", description);
	}
	return result;
}

void fillConfiguration(const pt::ptree& jsonConfigNode, pt::ptree& xmlConfigOut,
											 const utility::media::MediaProfilesManager& profilesMgr)
{
	fillConfiguration(jsonConfigNode, xmlConfigOut, profilesMgr.ReaderWriter()->ConfigsTree());
}
void fillConfiguration(const pt::ptree& jsonConfigNode, pt::ptree& xmlConfigOut, const pt::ptree& profiles)
{
	auto cfgToken = jsonConfigNode.get<std::string>("token");
	xmlConfigOut.add("<xmlattr>.token", cfgToken);
	xmlConfigOut.add("tt:Name", jsonConfigNode.get<std::string>("Name"));
	unsigned count = 0;
	for (const auto& [_, profile] : profiles.get_child("MediaProfiles"))
		if (profile.get<std::string>("Analytics", "") == cfgToken)
			++count;
	xmlConfigOut.add("tt:UseCount", count);
	pt::ptree analyticsEngine;
	fillInstalledModules(jsonConfigNode, analyticsEngine, "tt:AnalyticsModule");
	xmlConfigOut.add_child("tt:AnalyticsEngineConfiguration", analyticsEngine);
	pt::ptree rules;
	if (auto configured = jsonConfigNode.get_child_optional("rules"))
		for (const auto& [_, rule] : *configured)
			rules.add_child("tt:Rule", utility::AnalyticsRules::RuleXml(rule));
	xmlConfigOut.add_child("tt:RuleEngineConfiguration", rules);
}
struct RulesHandler : public OnvifRequestBase
{
	std::shared_ptr<utility::AnalyticsRules> detector_;
	RulesHandler(const std::string& operation, const std::map<std::string, std::string>& ns,
							 const std::shared_ptr<pt::ptree>& configs, std::shared_ptr<utility::AnalyticsRules> detector)
			: OnvifRequestBase(operation,
												 operation.starts_with("Get") ? auth::SECURITY_LEVELS::READ_MEDIA
																											: auth::SECURITY_LEVELS::ACTUATE,
												 ns, configs),
				detector_(std::move(detector))
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		bool fault = false;
		try
		{
			envelope.add_child("s:Body.tan:" + name() + "Response", detector_->Execute(name(), request->content.string()));
		}
		catch (const utility::RuleFault& error)
		{
			fault = true;
			envelope.put("s:Body.s:Fault.s:Code.s:Value", error.receiver ? "s:Receiver" : "s:Sender");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Value", error.receiver ? "ter:Action" : "ter:InvalidArgVal");
			envelope.put("s:Body.s:Fault.s:Code.s:Subcode.s:Subcode.s:Value", "ter:" + error.detail);
			envelope.put("s:Body.s:Fault.s:Reason.s:Text", error.what());
			envelope.put("s:Body.s:Fault.s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		}
		pt::ptree document;
		document.add_child("s:Envelope", envelope);
		std::ostringstream out;
		pt::write_xml(out, document);
		if (fault)
			utility::http::fillResponseWithHeaders(*response, out.str(), utility::http::ClientErrorDefaultWriter);
		else
			utility::http::fillResponseWithHeaders(*response, out.str());
	}
};

namespace
{
class ModuleFault : public std::runtime_error
{
public:
	explicit ModuleFault(const char* detail, const char* subcode = "ter:InvalidArgVal", bool receiver = false)
			: std::runtime_error(detail), subcode(subcode), receiver(receiver)
	{
	}
	const char* subcode;
	bool receiver;
};

bool isSimple(const pt::ptree& node)
{
	return node.empty() || (node.size() == 1 && node.count("<xmlattr>") == 1);
}

pt::ptree moduleOptions(const pt::ptree& config, const pt::ptree* type)
{
	pt::ptree result;
	bool available = false;
	for (const auto& module : scene::Modules())
	{
		if ((type && type->data() != module.type) || !utility::AnalyticsRules::SupportsModule(config, module.name))
			continue;
		available = true;
		for (const auto& parameter : module.parameters)
		{
			if (!parameter.range)
				continue;
			pt::ptree option;
			option.put("<xmlattr>.Name", parameter.name);
			option.put("<xmlattr>.AnalyticsModule", module.type);
			option.put("<xmlattr>.xmlns:osrv", scene::ModuleNamespace);
			option.put("tt:FloatRange.tt:Min", parameter.range->min);
			option.put("tt:FloatRange.tt:Max", parameter.range->max);
			result.add_child("tan:Options", option);
		}
	}
	if (type && !available)
		throw ModuleFault("TypeNotExistent");
	return result;
}

void updateParameters(const pt::ptree& parameters, const scene::Module* module, pt::ptree& settings)
{
	std::set<std::string> names;
	if (!boost::algorithm::trim_copy(parameters.data()).empty())
		throw ModuleFault("InvalidModule");
	for (const auto& [key, item] : parameters)
	{
		const auto& attrs = item.get_child("<xmlattr>");
		auto name = attrs.get<std::string>("Name");
		auto value = boost::algorithm::trim_copy(attrs.get<std::string>("Value"));
		if (key != "tt:SimpleItem" || !isSimple(item) || !boost::algorithm::trim_copy(item.data()).empty() ||
				attrs.size() != 2 || !module || !names.insert(name).second)
			throw ModuleFault("InvalidModule");
		const auto parameter = std::ranges::find(module->parameters, name, &scene::ModuleParameter::name);
		if (parameter == module->parameters.end())
			throw ModuleFault("InvalidModule");
		if (parameter->range)
		{
			std::string_view number(value);
			if (number.starts_with('+') && number.size() > 1 && number[1] != '-')
				number.remove_prefix(1);
			double parsed{};
			const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), parsed);
			if (error != std::errc{} || end != number.data() + number.size() || !std::isfinite(parsed) ||
					parsed < parameter->range->min || parsed > parameter->range->max)
				throw ModuleFault("InvalidModule");
			settings.put(name, static_cast<float>(parsed));
		}
		else
		{
			if (value != "true" && value != "false" && value != "1" && value != "0")
				throw ModuleFault("InvalidModule");
			settings.put(name, value == "true" || value == "1");
		}
	}
}
} // namespace

pt::ptree executeModuleRequest(const std::string& operation, const std::string& xml,
															 utility::media::MediaProfilesManager& manager, utility::AnalyticsRules& rules)
{
	const auto lock = manager.Lock();
	try
	{
		const auto document = utility::ParseAnalyticsXml(xml);
		const auto& body = document.get_child("s:Envelope.s:Body");
		if (body.size() != 1 || body.front().first != "tan:" + operation)
			throw ModuleFault("InvalidModule");
		const auto& request = body.front().second;
		if (!boost::algorithm::trim_copy(request.data()).empty())
			throw ModuleFault("InvalidModule");

		auto entry = request.begin();
		const pt::ptree* type = nullptr;
		if ((operation == "GetAnalyticsModuleOptions" || operation == "GetSupportedMetadata") && entry != request.end() &&
				entry->first == "tan:Type")
		{
			type = &entry++->second;
			if (!isSimple(*type) || type->data().empty())
				throw ModuleFault("TypeNotExistent");
		}
		pt::ptree result;
		if (operation == "GetSupportedMetadata")
		{
			if (entry != request.end())
				throw ModuleFault("TypeNotExistent");
			for (const auto& module : scene::Modules())
			{
				if (type && type->data() != module.type)
					continue;
				pt::ptree metadata;
				metadata.put("<xmlattr>.Type", module.type);
				metadata.put("<xmlattr>.xmlns:osrv", scene::ModuleNamespace);
				metadata.add_child("tan:SampleFrame", scene::FrameXml(rules.SupportedScene(module.name)));
				result.add_child("tan:AnalyticsModule", metadata);
			}
			if (result.empty())
				throw ModuleFault("TypeNotExistent");
			return result;
		}

		if (entry == request.end() || entry->first != "tan:ConfigurationToken" || !isSimple(entry->second) ||
				request.count("tan:ConfigurationToken") != 1)
			throw ModuleFault("NoConfig");
		const auto token = entry++->second.data();
		const auto& config = manager.GetConfigByToken(token, "Analytics");
		if (operation.starts_with("Get"))
		{
			if (entry != request.end())
				throw ModuleFault("InvalidModule");
			if (operation == "GetAnalyticsModuleOptions")
				return moduleOptions(config, type);
			if (operation == "GetSupportedAnalyticsModules")
				result.add_child("tan:SupportedAnalyticsModules", supportedModules(config));
			else
				fillInstalledModules(config, result, "tan:AnalyticsModule");
			return result;
		}

		const bool create = operation == "CreateAnalyticsModules";
		const bool remove = operation == "DeleteAnalyticsModules";
		const auto invalid = remove ? "NameNotExistent" : "InvalidModule";
		if (entry == request.end())
			throw ModuleFault(invalid);

		const pt::ptree empty;
		const auto& legacy = config.get_child("analyticsModules", empty);
		const auto& previous = config.get_child(scene::TrackerSettingsKey, empty);
		auto settings = previous;
		std::set<std::string> names;
		for (; entry != request.end(); ++entry)
		{
			const auto& [key, node] = *entry;
			if (key != (remove ? "tan:AnalyticsModuleName" : "tan:AnalyticsModule"))
				throw ModuleFault(invalid);
			const auto name = remove ? node.data() : node.get<std::string>("<xmlattr>.Name", "");
			if (name.empty() || !names.insert(name).second || (remove && !isSimple(node)))
				throw ModuleFault(invalid);

			const auto& modules = scene::Modules();
			const auto requestedType = node.get<std::string>("<xmlattr>.Type", "");
			auto module = std::ranges::find_if(modules, [&](const auto& item) {
				return (create ? item.type == requestedType : item.name == name) &&
							 utility::AnalyticsRules::SupportsModule(config, item.name, !create);
			});
			auto old = std::ranges::find_if(
					legacy, [&](const auto& item) { return item.second.template get<std::string>("Name") == name; });
			if (remove)
			{
				if (module == modules.end() && old == legacy.end())
					throw ModuleFault("NameNotExistent");
				continue;
			}
			if (!boost::algorithm::trim_copy(node.data()).empty() || node.count("tt:Parameters") != 1 || node.size() != 2 ||
					node.get_child("<xmlattr>").size() != 2 || requestedType.empty())
				throw ModuleFault("InvalidModule");
			if (create && module == modules.end())
				throw ModuleFault("InvalidModule");
			if (!create)
			{
				if (module == modules.end() && old == legacy.end())
					throw ModuleFault("NameNotExistent");
				const auto installedType = module == modules.end() ? old->second.get<std::string>("Type") : module->type;
				if (requestedType != installedType)
					throw ModuleFault("TypeChangeProhibited", "ter:Action", true);
			}
			pt::ptree proposed;
			updateParameters(node.get_child("tt:Parameters"), module == modules.end() ? nullptr : &*module,
											 create ? proposed : settings);
		}
		if (create || remove)
			throw ModuleFault("FixedModules", "ter:Action");

		if (settings != previous)
		{
			auto& current = const_cast<pt::ptree&>(config);
			auto updated = current;
			updated.put_child(scene::TrackerSettingsKey, settings);
			try
			{
				rules.CommitTrackerSettings(token, settings, [&] {
					current.swap(updated);
					try
					{
						manager.ReaderWriter()->Save(/*notify=*/false);
					}
					catch (...)
					{
						current.swap(updated);
						throw;
					}
				});
			}
			catch (const std::exception&)
			{
				throw ModuleFault("ConfigurationConflict", "ter:Action", true);
			}
		}
		return result;
	}
	catch (const pt::ptree_error&)
	{
		throw ModuleFault("InvalidModule");
	}
}

struct SceneDescriptionHandler : public OnvifRequestBase
{
	utility::media::MediaProfilesManager& manager;
	std::shared_ptr<utility::AnalyticsRules> rules;
	SceneDescriptionHandler(const std::string& operation, const std::map<std::string, std::string>& ns,
													const std::shared_ptr<pt::ptree>& configs, utility::media::MediaProfilesManager& manager,
													std::shared_ptr<utility::AnalyticsRules> rules)
			: OnvifRequestBase(operation,
												 operation.starts_with("Get") ? auth::SECURITY_LEVELS::READ_MEDIA
																											: auth::SECURITY_LEVELS::ACTUATE,
												 ns, configs),
				manager(manager), rules(std::move(rules))
	{
	}
	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		auto write = utility::http::NoErrorDefaultWriter;
		try
		{
			envelope.add_child("s:Body.tan:" + name() + "Response",
												 executeModuleRequest(name(), request->content.string(), manager, *rules));
		}
		catch (const ModuleFault& error)
		{
			auto& fault = envelope.add_child("s:Body.s:Fault", {});
			fault.put("s:Code.s:Value", error.receiver ? "s:Receiver" : "s:Sender");
			fault.put("s:Code.s:Subcode.s:Value", error.subcode);
			fault.put("s:Code.s:Subcode.s:Subcode.s:Value", "ter:" + std::string(error.what()));
			fault.put("s:Reason.s:Text", error.what());
			fault.put("s:Reason.s:Text.<xmlattr>.xml:lang", "en");
			write = error.receiver ? utility::http::ServerErrorDefaultWriter : utility::http::ClientErrorDefaultWriter;
		}
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream out;
		pt::write_xml(out, root);
		utility::http::fillResponseWithHeaders(*response, out.str(), write);
	}
};

struct GetServiceCapabilitiesHandler : public OnvifRequestBase
{
private:
	const pt::ptree& m_device_service_configs;

public:
	GetServiceCapabilitiesHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& configs,
																const pt::ptree& device_service_configs)
			: OnvifRequestBase(GetServiceCapabilities, auth::SECURITY_LEVELS::PRE_AUTH, xs, configs),
				m_device_service_configs(device_service_configs)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		const auto& services = m_device_service_configs.find("GetServices");
		const auto& analytics_services_info = std::ranges::find_if(services->second, [](const auto& pt) {
			return pt.second.template get<std::string>("namespace") == "http://www.onvif.org/ver20/analytics/wsdl";
		});
		const pt::ptree empty;
		const auto& caps = analytics_services_info == services->second.end()
													 ? empty
													 : analytics_services_info->second.get_child("Capabilities", empty);

		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		envelope_tree.add_child("s:Body.tan:GetServiceCapabilitiesResponse.tan:Capabilities", serviceCapabilities(caps));

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

pt::ptree serviceCapabilities(const pt::ptree& configured)
{
	pt::ptree capabilities;
	for (const auto& [key, node] : configured)
		capabilities.put("<xmlattr>." + key, node.data());
	capabilities.put("<xmlattr>.AnalyticsModuleSupport", ModuleSupport);
	capabilities.put("<xmlattr>.AnalyticsModuleOptionsSupported", true);
	return capabilities;
}

} // namespace analytics

AnalyticsService::AnalyticsService(const std::string& service_uri, const std::string& service_name,
																	 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)
{
	for (const auto* operation :
			 {"GetAnalyticsModules", "GetSupportedAnalyticsModules", "GetSupportedMetadata", "GetAnalyticsModuleOptions",
				"ModifyAnalyticsModules", "CreateAnalyticsModules", "DeleteAnalyticsModules"})
		requestHandlers_.push_back(std::make_shared<analytics::SceneDescriptionHandler>(
				operation, xml_namespaces_, configs_ptree_, *srv->MediaProfilesManager(), srv->Rules()));
	requestHandlers_.push_back(std::make_shared<analytics::GetServiceCapabilitiesHandler>(
			xml_namespaces_, configs_ptree_, *srv->DeviceService()->Configs()));
	for (const auto* operation :
			 {"GetSupportedRules", "GetRuleOptions", "GetRules", "CreateRules", "ModifyRules", "DeleteRules"})
		requestHandlers_.push_back(
				std::make_shared<analytics::RulesHandler>(operation, xml_namespaces_, configs_ptree_, srv->Rules()));
}

} // namespace osrv
