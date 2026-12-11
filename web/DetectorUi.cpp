#include "DetectorUi.h"
#include "../Server.h"
#include "../onvif_services/event_service.h"
#include "../onvif_services/EventSource.h"
#include "../utility/AnalyticsRules.h"
#include "../utility/ChannelTopology.h"
#include "../utility/ConfigValidation.h"
#include "../utility/MediaProfilesManager.h"
#include <algorithm>
#include <boost/json/src.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <fstream>
#include <boost/property_tree/xml_parser.hpp>
#include <sstream>

namespace osrv
{
namespace
{
using Tree = boost::property_tree::ptree;
namespace json = boost::json;

std::string ReadDocument(const std::string& path)
{
	std::ifstream stream(path);
	if (!stream)
		throw std::system_error(errno, std::generic_category(), "Cannot read event.config");
	return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

Tree Parse(const std::string& bytes)
{
	Tree tree;
	std::istringstream input(bytes);
	boost::property_tree::read_json(input, tree);
	return tree;
}

void CheckUniqueKeys(const Tree& tree)
{
	std::set<std::string> seen;
	for (const auto& [key, value] : tree)
	{
		if (!key.empty() && !seen.insert(key).second)
			throw std::invalid_argument("Duplicate JSON property");
		CheckUniqueKeys(value);
	}
}

const std::vector<std::string> Types{
		"tt:MotionRegionDetector",		"tt:LineDetector",	 "tt:LineCounting", "tt:FieldDetector",
		"tt:LicensePlateRecognition", "tt:FaceRecognition"};
Tree Settings(const Tree& events, const std::string& id, const std::shared_ptr<DetectorControls>& controls, const std::string& source = {})
{
	const auto section = DetectorControls::Section(id);
	Tree settings = events.get_child(section, Tree{});
	const auto path = "ChannelDetectors." + source + "." + section + ".";
	settings.put("Enabled", controls->Enabled(id, source));
	settings.put("AutoGenerateEvents", events.get<bool>(path + "AutoGenerateEvents",
															events.get<bool>(section + ".AutoGenerateEvents", true)));
	settings.put("EventGenerationTimeout", events.get<int>(path + "EventGenerationTimeout",
															events.get<int>(section + ".EventGenerationTimeout", 30)));
	return settings;
}
std::string Json(const Tree& value)
{
	std::ostringstream out;
	boost::property_tree::write_json(out, value, false);
	return out.str();
}
std::string Array(const std::vector<Tree>& values)
{
	std::string out = "[";
	for (const auto& value : values)
	{
		if (out.size() > 1)
			out += ',';
		out += Json(value);
	}
	return out + "]";
}
} // namespace
DetectorUi::DetectorUi(IOnvifServer& server)
		: events_path_(server.ConfigsPath() + "/event.config"), rules_(server.Rules()), configs_(server.GetServerConfigs()),
			events_bytes_(ReadDocument(events_path_)), events_(Parse(events_bytes_))
{
	if (const auto* topology = server.MediaProfilesManager()->Topology())
		for (const auto& [_, channel] : topology->Channels())
			channel_sources_.push_back(channel.get<std::string>("videoSource.token"));

	for (const auto* id : {"MotionAlarm", "CellMotion", "AudioDetection"})
		configs_->detectors->Register(id, events_.get<std::string>(std::string(id) + ".Topic"),
																	events_.get<bool>(std::string(id) + ".Enabled", true));
}
std::string DetectorUi::Read() const
{
	std::lock_guard lock(mutex_);
	std::vector<Tree> simple;
	for (const auto* id : {"MotionAlarm", "CellMotion", "AudioDetection"})
	{
		Tree item;
		item.put("id", id);
		item.put("enabled", configs_->detectors->Enabled(id));
		item.put_child("settings", Settings(events_, id, configs_->detectors));
		item.put("manual_available", !configs_->event_source.expired());
		simple.push_back(item);
	}
	std::vector<Tree> families;
	for (const auto& type : Types)
	{
		Tree item;
		item.put("id", type);
		item.put_child("settings", Settings(events_, type, configs_->detectors));
		item.put("interval_seconds", item.get<std::string>("settings.EventGenerationTimeout"));
		item.put("enabled", configs_->detectors->Enabled(type));
		item.put("manual_available", !configs_->event_source.expired());
		families.push_back(item);
	}
	std::vector<Tree> scoped;
	const auto eventSource = configs_->event_source.lock();
	for (const auto& video : rules_->VideoSources())
		for (const auto& family : families)
		{
			const auto id = family.get<std::string>("id");
			Tree item = family;
			item.put("source", video);
			item.put_child("settings", Settings(events_, id, configs_->detectors, video));
			item.put("interval_seconds", item.get<int>("settings.EventGenerationTimeout"));
			item.put("enabled", configs_->detectors->Enabled(id, video));
			item.put("manual_available", eventSource && eventSource->HasDetector(id, video));
			scoped.push_back(std::move(item));
		}
	std::vector<Tree> scopedSimple, channelSources;
	for (const auto& video : channel_sources_)
	{
		Tree source;
		source.put("token", video);
		channelSources.push_back(std::move(source));
		for (const auto& base : simple)
		{
			const auto id = base.get<std::string>("id");
			if (!eventSource || !eventSource->HasDetector(id, video))
				continue;
			auto item = base;
			item.put("source", video);
			item.put("enabled", configs_->detectors->Enabled(id, video));
			item.put_child("settings", Settings(events_, id, configs_->detectors, video));
			scopedSimple.push_back(std::move(item));
		}
	}
	std::string out = "{\"families\":" + Array(families) + ",\"scoped_families\":" + Array(scoped) +
										",\"channel_sources\":" + Array(channelSources) + ",\"scoped_simple\":" + Array(scopedSimple) +
										",\"rules_enabled\":" + std::string(configs_->detectors->Enabled("rules") ? "true" : "false") +
										",\"max_rules\":4,\"simple\":" + Array(simple) + ",\"configurations\":[";
	bool first = true;
	const auto snapshot = rules_->Snapshot();
	for (const auto& [_, cfg] : snapshot.get_child("Analytics"))
	{
		if (!first)
			out += ',';
		first = false;
		const auto token = cfg.get<std::string>("token");
		Tree header;
		header.put("token", token);
		header.put("name", cfg.get<std::string>("Name", token));
		for (const auto& [__, src] : snapshot.get_child("VideoSource"))
			for (const auto& [key, compatible] : src.get_child("CompatibleAnalyticsConfigurations", Tree{}))
				if (compatible.data() == token && !header.get_child_optional("bounds"))
				{
					header.put_child("bounds", src.get_child("Bounds"));
					header.put("source", src.get<std::string>("SourceToken"));
				}
		auto prefix = Json(header);
		prefix.erase(prefix.find_last_of('}'));
		out += prefix + ",\"rules\":[";
		bool firstRule = true;
		for (const auto& [__, rule] : cfg.get_child("rules"))
		{
			if (!firstRule)
				out += ',';
			firstRule = false;
			Tree item = rule;
			item.put("enabled", configs_->detectors->RuleEnabled(token, rule.get<std::string>("Name")));
			out += Json(item);
		}
		out += "],\"templates\":[";
		bool firstType = true;
		for (const auto& type : Types)
		{
			if (!header.get_child_optional("bounds"))
				break;
			if (!utility::AnalyticsRules::SupportsRule(cfg, type))
				continue;
			if (!firstType)
				out += ',';
			firstType = false;
			out += Json(rules_->DefaultRule(token, type));
		}
		out += "]}";
	}
		json::array detectors, choices, parents;
	json::object aliases;
	if (eventSource)
	{
		const auto catalog = eventSource->CustomDetectors();
		const auto sourceChoices = eventSource->CustomSources();
		const auto document = json::parse(events_bytes_).as_object();
		const auto* definitions = document.if_contains("CustomDetectors");
		for (std::size_t index = 0; index < catalog->size(); ++index)
		{
			const auto& detector = (*catalog)[index];
			json::object item = {{"definition", definitions->as_array()[index]}, {"topic", detector.topic},
					{"enabled", detector.enabled}, {"automatic", detector.automatic}, {"interval", detector.interval}};
			try
			{
				event::ResolveCustomSources(detector, sourceChoices, "/CustomDetectors/" + std::to_string(index));
			}
			catch (const utility::ConfigValidationError& error)
			{
				json::array issues;
				for (const auto& [_, issue] : error.issues)
					issues.push_back(json::parse(Json(issue)));
				item["validation_errors"] = std::move(issues);
			}
			detectors.push_back(std::move(item));
		}
		for (const auto& choice : sourceChoices)
		{
			const auto& binding = choice.binding;
			json::object item = {{"Kind", binding.kind}, {"Value", binding.value}, {"label", choice.label}};
			if (binding.kind == "analytics" || binding.kind == "rule")
				item["VideoSource"] = binding.videoSource;
			if (binding.kind == "rule")
				item["Configuration"] = binding.configuration;
			choices.push_back(std::move(item));
		}
		for (const auto& [_, topic] : event::CustomTopicChoices(*catalog))
			parents.emplace_back(topic.data());
		for (const auto& [prefix, canonical] : event::CustomTopicAliases())
			aliases[prefix] = canonical;
	}
	return out + "],\"custom_detectors\":" + json::serialize(detectors) + ",\"custom_sources\":" +
			json::serialize(choices) + ",\"custom_parents\":" + json::serialize(parents) +
			",\"custom_topic_aliases\":" + json::serialize(aliases) +
			",\"custom_topic_prefix\":" + json::serialize(event::CustomDetectorTopicPrefix()) +
			",\"event_revision\":\"" + EventRevision() + "\"}";
}
std::string DetectorUi::EventRevision() const
{
	return configs_->journal->Instance() + "-" + std::to_string(event_revision_);
}

void DetectorUi::SaveEventSettings(std::string bytes,
		const std::function<void(Tree&, const std::function<void()>&)>& commit)
{
	std::lock_guard fileLock(*configs_->event_config_mutex);
	if (ReadDocument(events_path_) != events_bytes_)
		throw utility::RuleFault("ConfigFileChanged", true);
	utility::ValidateConfig("event.config", bytes);
	auto current = Parse(bytes);
	utility::media::ConfigsReaderWriter writer(events_path_);
	commit(current, [&] {
		if (ReadDocument(events_path_) != events_bytes_)
			throw utility::RuleFault("ConfigFileChanged", true);
		writer.SaveJson(bytes);
	});
	events_ = std::move(current);
	events_bytes_ = std::move(bytes);
	++event_revision_;
}

void DetectorUi::ChangeCustom(const Tree& command, std::string_view request)
{
	const auto source = configs_->event_source.lock();
	if (!source)
		throw utility::RuleFault("DetectorUnavailable", true);
	CheckUniqueKeys(command);
	const auto payload = json::parse(request).as_object();
	const auto action = command.get<std::string>("action");
	const auto id = std::string(payload.at("id").as_string());
	for (const auto& entry : payload)
	{
		const auto key = entry.key();
		if (key != "action" && key != "id" &&
				!(key == "revision" && action != "custom_run") &&
				!(key == "definition" && (action == "custom_create" || action == "custom_update")))
			throw std::invalid_argument("Unknown custom detector command field");
	}
	if (action == "custom_run")
	{
		source->RunCustomDetector(id);
		return;
	}
	if (action != "custom_create" && action != "custom_update" && action != "custom_delete")
		throw std::invalid_argument("Unknown custom detector action");
	if (payload.at("revision").as_string() != EventRevision())
		throw utility::RuleFault("SettingsChanged", true);
	auto document = json::parse(events_bytes_).as_object();
	auto& collection = document["CustomDetectors"];
	if (collection.is_null())
		collection.emplace_array();
	auto& definitions = collection.as_array();
	const auto found = std::ranges::find_if(definitions, [&](const auto& item) {
		return item.as_object().at("Id").as_string() == id;
	});
	if ((action == "custom_create") != (found == definitions.end()))
		throw utility::RuleFault("SettingsChanged", true);
	if (action == "custom_delete")
		definitions.erase(found);
	else
	{
		auto definition = payload.at("definition").as_object();
		if (const auto* submitted = definition.if_contains("Id");
				submitted && (!submitted->is_string() || submitted->as_string() != id))
			event::CustomDetectorError("/CustomDetectors/Id", "The definition ID must match the detector ID");
		definition["Id"] = id;
		if (found == definitions.end())
			definitions.push_back(std::move(definition));
		else
			*found = std::move(definition);
	}
	SaveEventSettings(json::serialize(document), [&](Tree& current, const auto& persist) {
		source->CommitCustomDetectors(event::PrepareCustomDetectors(current), id, persist);
	});
}

void DetectorUi::Change(const Tree& command, std::string_view request)
{
	std::lock_guard lock(mutex_);
	const auto action = command.get<std::string>("action");
	if (action.starts_with("custom_"))
	{
		ChangeCustom(command, request);
		return;
	}
	if (action == "settings" || action == "manual")
	{
		const auto id = command.get<std::string>("id");
		if (id != "MotionAlarm" && id != "CellMotion" && id != "AudioDetection" &&
				std::find(Types.begin(), Types.end(), id) == Types.end())
			throw std::invalid_argument("Unknown detector");
		const auto video = command.get<std::string>("source", "");
		if (!video.empty() && (video.size() > 64 ||
				video.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos))
			throw std::invalid_argument("Unknown video source");
		auto source = configs_->event_source.lock();
		if (!source || !source->HasDetector(id, video))
			throw utility::RuleFault("DetectorUnavailable", true);
		if (action == "manual")
		{
			const auto token = command.get<std::string>("configuration", "");
			const auto name = command.get<std::string>("name", "");
			if (!token.empty() || !name.empty())
			{
				bool found = false;
				const auto snapshot = rules_->Snapshot();
				bool compatible = video.empty();
				for (const auto& [_, config] : snapshot.get_child("VideoSource"))
					if (config.get<std::string>("SourceToken") == video)
						for (const auto& [__, candidate] : config.get_child("CompatibleAnalyticsConfigurations", Tree{}))
							compatible |= candidate.data() == token;
				for (const auto& [_, cfg] : snapshot.get_child("Analytics"))
					if (cfg.get<std::string>("token") == token)
						for (const auto& [__, rule] : cfg.get_child("rules"))
							if (rule.get<std::string>("Name") == name && rule.get<std::string>("Type") == id)
								found = true;
				if (!compatible || !found)
					throw utility::RuleFault("RuleNotExistent");
			}
			try
			{
				source->GenerateOnce(id, token, name, video);
			}
			catch (const std::runtime_error&)
			{
				throw utility::RuleFault("DetectorDisabled", true);
			}
			configs_->journal->Add("info", "system", "detectors",
														 "Manual detector step: " + id + (video.empty() ? "" : " on " + video));
			return;
		}
		if (const auto revision = command.get_optional<std::string>("revision");
				revision && *revision != EventRevision())
			throw utility::RuleFault("SettingsChanged", true);
		const auto& settings = command.get_child("settings");
		for (const auto& [key, _] : settings)
			if (key != "Enabled" && key != "AutoGenerateEvents" && key != "EventGenerationTimeout")
				throw std::invalid_argument("Setting is read-only or unknown: " + key);
		const auto base = DetectorControls::Section(id);
		auto document = json::parse(events_bytes_).as_object();
		auto* section = &document;
		if (!video.empty())
		{
			for (const auto& key : {std::string("ChannelDetectors"), video})
			{
				auto& node = (*section)[key];
				if (node.is_null())
					node.emplace_object();
				section = &node.as_object();
			}
		}
		auto& node = (*section)[base];
		if (node.is_null())
			node.emplace_object();
		const auto jsonSettings = json::parse(Json(settings)).as_object();
		for (const auto& entry : jsonSettings)
			node.as_object()[entry.key()] = entry.value();
		const auto scoped = video.empty() ? base : "ChannelDetectors." + video + "." + base;
		SaveEventSettings(json::serialize(document), [&](Tree& current, const auto& persist) {
			const auto interval = current.get<int>(scoped + ".EventGenerationTimeout",
					current.get<int>(base + ".EventGenerationTimeout", 30));
			const auto automatic = current.get<bool>(scoped + ".AutoGenerateEvents",
					current.get<bool>(base + ".AutoGenerateEvents", true));
			const auto enabled = current.get<bool>(scoped + ".Enabled", current.get<bool>(base + ".Enabled", true));
			source->Invoke([&] {
				persist();
				source->ConfigureDetector(id, interval, automatic, enabled, video);
			});
		});
	}
	else if (action == "detector")
	{
		const auto id = command.get<std::string>("id");
		if (id != "rules" && id != "MotionAlarm" && id != "CellMotion" &&
				id != "AudioDetection" && std::find(Types.begin(), Types.end(), id) == Types.end())
			throw std::invalid_argument("Unknown detector");
		configs_->detectors->Set(id, command.get<bool>("enabled"));
	}
	else
	{
		const auto token = command.get<std::string>("configuration");
		const auto name = command.get<std::string>("name");
		const auto snapshot = rules_->Snapshot();
		const Tree* config = nullptr;
		for (const auto& [_, cfg] : snapshot.get_child("Analytics"))
			if (cfg.get<std::string>("token") == token)
				config = &cfg;
		if (!config)
			throw utility::RuleFault("NoConfig");
		auto existing =
				std::find_if(config->get_child("rules").begin(), config->get_child("rules").end(),
										 [&](const auto& item) { return item.second.template get<std::string>("Name") == name; });
		if (action == "modify" || action == "delete")
		{
			if (existing == config->get_child("rules").end())
				throw utility::RuleFault("RuleNotExistent");
			if (existing->second != command.get_child("previous"))
				throw utility::RuleFault("SettingsChanged", true);
		}
		if (action == "toggle")
		{
			if (existing == config->get_child("rules").end())
				throw utility::RuleFault("RuleNotExistent");
			configs_->detectors->SetRule(token, name, command.get<bool>("enabled"));
		}
		else
		{
			const auto operation = action == "create"		? "CreateRules"
														 : action == "modify" ? "ModifyRules"
														 : action == "delete" ? "DeleteRules"
																									: "";
			if (std::string(operation).empty())
				throw std::invalid_argument("Unknown action");
			Tree request, envelope, document;
			request.put("tan:ConfigurationToken", token);
			if (action == "delete")
				request.put("tan:RuleName", name);
			else
			{
				auto rule = command.get_child("rule");
				if (rule.get<std::string>("Name") != name || name.size() > 256)
					throw utility::RuleFault("InvalidRule");
				const auto type = rule.get<std::string>("Type");
				if (std::find(Types.begin(), Types.end(), type) == Types.end())
					throw utility::RuleFault("InvalidRule");
				request.put_child("tan:Rule", utility::AnalyticsRules::RuleXml(rule));
			}
			envelope.put("<xmlattr>.xmlns:s", "http://www.w3.org/2003/05/soap-envelope");
			envelope.put("<xmlattr>.xmlns:tan", "http://www.onvif.org/ver20/analytics/wsdl");
			envelope.put("<xmlattr>.xmlns:tt", "http://www.onvif.org/ver10/schema");
			envelope.put("<xmlattr>.xmlns:axt", "http://www.onvif.org/ver20/analytics");
			envelope.put_child(std::string("s:Body.tan:") + operation, request);
			document.put_child("s:Envelope", envelope);
			std::ostringstream xml;
			boost::property_tree::write_xml(xml, document);
			try
			{
				rules_->Execute(operation, xml.str());
			}
			catch (const utility::RuleFault& error)
			{
				// Preserve ONVIF's ConfigurationConflict fault, exposing validation
				// details only at the administration JSON boundary.
				try
				{
					std::rethrow_if_nested(error);
				}
				catch (const utility::ConfigValidationError&)
				{
					throw;
				}
				catch (...)
				{
				}
				throw;
			}
		}
	}
	configs_->journal->Add("info", "system", "detectors", "Detector control or rule configuration updated: " + action);
}
} // namespace osrv
