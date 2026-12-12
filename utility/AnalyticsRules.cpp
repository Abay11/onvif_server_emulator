#include "AnalyticsRules.h"
#include "ConfigValidation.h"
#include "DetectorControls.h"
#include "DateTime.hpp"
#include "FieldDetector.h"
#include "LineDetector.h"
#include "LicensePlateRecognition.h"
#include "XmlParser.h"
#include <boost/algorithm/string/trim.hpp>
#include <boost/geometry.hpp>
#include <boost/geometry/geometries/point_xy.hpp>
#include <boost/geometry/geometries/polygon.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <cmath>
#include <exception>
#include <set>

namespace utility
{
namespace
{
using Tree = boost::property_tree::ptree;
namespace bg = boost::geometry;
using Point = bg::model::d2::point_xy<double>;
using Polygon = bg::model::polygon<Point>;
const std::string Schema = "http://www.onvif.org/ver10/schema";
const std::string Analytics = "http://www.onvif.org/ver20/analytics/wsdl";
const std::string Rules = "http://www.onvif.org/ver20/analytics";

using Namespaces = std::map<std::string, std::string>;

void readNamespaces(const Tree& node, Namespaces& ns)
{
	if (auto attrs = node.get_child_optional("<xmlattr>"))
		for (const auto& [key, value] : *attrs)
			if (key == "xmlns")
				ns[""] = value.data();
			else if (key.starts_with("xmlns:"))
				ns[key.substr(6)] = value.data();
}

std::string qname(std::string value, const Namespaces& ns)
{
	boost::algorithm::trim(value);
	auto colon = value.find(':');
	auto prefix = colon == std::string::npos ? "" : value.substr(0, colon);
	auto local = colon == std::string::npos ? value : value.substr(colon + 1);
	if (local.empty() || local.find_first_of(": \t\r\n") != std::string::npos ||
			(colon != std::string::npos && prefix.empty()))
		return {};
	const auto binding = ns.find(prefix);
	if (!prefix.empty() && (binding == ns.end() || binding->second.empty()))
		return {};
	const auto uri = binding == ns.end() ? std::string_view{} : std::string_view(binding->second);
	if (uri == Schema)
		return "tt:" + local;
	if (uri == Analytics)
		return "tan:" + local;
	if (uri == Rules)
		return "axt:" + local;
	if (uri == "http://www.w3.org/2003/05/soap-envelope")
		return "s:" + local;
	if (uri == osrv::scene::ModuleNamespace)
		return "osrv:" + local;
	return "{" + std::string(uri) + "}" + local;
}

// Resolve element names and QName values where they are declared.
Tree canonical(const Tree& input, const Namespaces& ns)
{
	Tree result;
	result.data() = input.data();
	for (const auto& [key, value] : input)
	{
		if (key == "<xmlattr>")
		{
			for (const auto& [attr, content] : value)
				if (attr != "xmlns" && !attr.starts_with("xmlns:"))
					result.put("<xmlattr>." + attr, attr == "Type" ? qname(content.data(), ns) : content.data());
		}
		else if (key != "<xmlcomment>")
		{
			auto bindings = ns;
			readNamespaces(value, bindings);
			auto name = qname(key, bindings);
			auto child = canonical(value, bindings);
			if (name == "tan:RuleType" || name == "tan:Type")
				child.data() = qname(value.data(), bindings);
			result.push_back({name, std::move(child)});
		}
	}
	return result;
}

Tree& config(Tree& profiles, const std::string& token)
{
	for (auto& [_, node] : profiles.get_child("Analytics"))
		if (node.get<std::string>("token") == token)
			return node;
	throw RuleFault("NoConfig");
}

const Tree& source(const Tree& profiles, const std::string& token)
{
	const Tree empty;
	for (const auto& [_, node] : profiles.get_child("VideoSource"))
		for (const auto& [key, compatible] : node.get_child("CompatibleAnalyticsConfigurations", empty))
			if (compatible.data() == token)
				return node;
	throw RuleFault("ConfigurationConflict", true);
}

Polygon polygon(const Tree& points)
{
	Polygon result;
	for (const auto& [_, point] : points)
		bg::append(result.outer(), Point(point.get<double>("x"), point.get<double>("y")));
	bg::correct(result);
	return result;
}

Tree defaults(const Tree& src)
{
	Tree result, points;
	result.put("Armed", true);
	result.put("Sensitivity", 0.5);
	auto x = src.get<double>("Bounds.x"), y = src.get<double>("Bounds.y");
	auto w = src.get<double>("Bounds.width"), h = src.get<double>("Bounds.height");
	for (const auto& [px, py] : {std::pair{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}})
	{
		Tree point;
		point.put("x", px);
		point.put("y", py);
		points.push_back({"", point});
	}
	result.add_child("Polygon", points);
	return result;
}

Tree readRule(const Tree& xml, const Tree& src, const Tree* previous)
{
	if (xml.get<std::string>("<xmlattr>.Type") == face::Type)
		return face::ReadRule(xml, previous);
	if (xml.get<std::string>("<xmlattr>.Type") == lpr::Type)
		return lpr::ReadRule(xml, previous);
	if (xml.get<std::string>("<xmlattr>.Type") == field::Type)
		return field::ReadRule(xml, previous);
	if (xml.get<std::string>("<xmlattr>.Type") == counting::Type)
		return counting::ReadRule(xml, previous);
	if (xml.get<std::string>("<xmlattr>.Type") == line::Type)
		return line::ReadRule(xml, previous);
	if (xml.get<std::string>("<xmlattr>.Type") != "tt:MotionRegionDetector")
		throw RuleFault("InvalidRule");
	if (xml.count("tt:Parameters") != 1 || xml.size() != 2)
		throw RuleFault("InvalidRule");
	Tree result;
	result.put("Name", xml.get<std::string>("<xmlattr>.Name"));
	if (result.get<std::string>("Name").empty())
		throw RuleFault("InvalidRule");
	result.put("Type", "tt:MotionRegionDetector");
	Tree region = previous ? previous->get_child("MotionRegion") : defaults(src);
	const auto& params = xml.get_child("tt:Parameters");
	if (params.size() > 1)
		throw RuleFault("InvalidRule");
	if (!params.empty())
	{
		const auto& [key, item] = params.front();
		if (key != "tt:ElementItem" || item.get<std::string>("<xmlattr>.Name") != "MotionRegion")
			throw RuleFault("InvalidRule");
		const auto& value = item.get_child("axt:MotionRegionConfig");
		if (item.size() != 2)
			throw RuleFault("InvalidRule"); // attributes and exactly one payload
		if (auto armed = value.get_optional<std::string>("<xmlattr>.Armed"))
		{
			if (*armed != "true" && *armed != "false" && *armed != "1" && *armed != "0")
				throw RuleFault("InvalidRule");
			region.put("Armed", *armed == "true" || *armed == "1");
		}
		if (auto sensitivity = value.get_optional<double>("<xmlattr>.Sensitivity"))
			region.put("Sensitivity", *sensitivity);
		else if (value.get_optional<std::string>("<xmlattr>.Sensitivity"))
			throw RuleFault("InvalidRule");
		if (auto points = value.get_child_optional("tt:Polygon"))
		{
			Tree list;
			for (const auto& [pointKey, point] : *points)
			{
				if (pointKey != "tt:Point")
					throw RuleFault("InvalidRule");
				Tree p;
				p.put("x", point.get<double>("<xmlattr>.x"));
				p.put("y", point.get<double>("<xmlattr>.y"));
				list.push_back({"", p});
			}
			region.put_child("Polygon", list);
		}
		if (value.count("tt:Polygon") > 1 || value.count("axt:PresetToken"))
			throw RuleFault("InvalidRule");
		for (const auto& [child, _] : value)
			if (child != "<xmlattr>" && child != "tt:Polygon")
				throw RuleFault("InvalidRule");
	}
	auto sensitivity = region.get<double>("Sensitivity");
	if (!std::isfinite(sensitivity) || sensitivity < 0 || sensitivity > 1)
		throw RuleFault("InvalidRule");
	const auto& points = region.get_child("Polygon");
	if (points.size() < 3 || points.size() > 8)
		throw RuleFault("InvalidRule");
	for (const auto& [_, p] : points)
	{
		auto x = p.get<double>("x"), y = p.get<double>("y");
		if (!std::isfinite(x) || !std::isfinite(y) || x < src.get<double>("Bounds.x") || y < src.get<double>("Bounds.y") ||
				x > src.get<double>("Bounds.x") + src.get<double>("Bounds.width") ||
				y > src.get<double>("Bounds.y") + src.get<double>("Bounds.height"))
			throw RuleFault("InvalidRule");
	}
	if (!bg::is_valid(polygon(points)))
		throw RuleFault("InvalidRule");
	result.add_child("MotionRegion", region);
	return result;
}
} // namespace

Tree ParseAnalyticsXml(const std::string& xml)
{
	return canonical(exns::to_ptree(xml), {});
}

bool AnalyticsRules::SupportsRule(const Tree& cfg, std::string_view type)
{
	const auto supported = cfg.get_child_optional("supportedRules");
	return !supported || std::ranges::any_of(*supported, [&](const auto& item) { return item.second.data() == type; });
}

bool AnalyticsRules::SupportsModule(const Tree& cfg, std::string_view name, bool installed)
{
	const auto supported = cfg.get_child_optional("supportedSceneModules");
	if (supported && std::ranges::none_of(*supported, [&](const auto& item) { return item.second.data() == name; }))
		return false;
	const auto modules = cfg.get_child_optional("sceneModules");
	return !installed || !modules || std::ranges::any_of(*modules, [&](const auto& item) {
		return item.second.data() == name;
	});
}

namespace
{
std::deque<AnalyticsRules::Message> TakePending(std::deque<AnalyticsRules::Message>& queue, std::string_view source)
{
	if (source.empty())
		return std::exchange(queue, {});
	std::deque<AnalyticsRules::Message> result;
	std::erase_if(queue, [&](auto& message) {
		if (message.VideoSource() != source)
			return false;
		result.push_back(std::move(message));
		return true;
	});
	return result;
}

bool DependenciesAvailable(const Tree& cfg, std::string_view type)
{
	if (type == lpr::Type)
		return AnalyticsRules::SupportsModule(cfg, osrv::scene::LprModule, true);
	if (type == face::Type)
		return AnalyticsRules::SupportsModule(cfg, osrv::scene::FaceModule, true);
	if (type == line::Type || type == counting::Type || type == field::Type)
		return AnalyticsRules::SupportsModule(cfg, osrv::scene::ModuleName, true);
	return true;
}
} // namespace

AnalyticsRules::AnalyticsRules(const Tree& profiles, SaveRules save, Clock clock, lpr::Images images,
															 face::Images faces)
		: profiles_(profiles), save_(std::move(save)), clock_(std::move(clock)), images_(std::move(images)),
			faces_(std::move(faces))
{
	for (const auto& pair : images_)
		scene_images_.push_back(std::make_shared<const osrv::scene::Image>(pair.sceneUri, pair.scene.base64));
	for (const auto& image : faces_)
		face_scene_images_.push_back(std::make_shared<const osrv::scene::Image>(image.previewUri, image.preview.base64));
	for (auto& [_, cfg] : profiles_.get_child("Analytics"))
	{
		if (!cfg.get_child_optional("rules"))
			cfg.add_child("rules", Tree{});
		if (cfg.get_child("rules").size() > 4)
			throw RuleFault("TooManyRules", true);
		const Tree empty;
		for (const auto& [key, module] : cfg.get_child("sceneModules", empty))
			if (!SupportsModule(cfg, module.data()))
				throw RuleFault("ConfigurationConflict", true);
		std::set<std::string> names;
		for (auto& [__, rule] : cfg.get_child("rules"))
		{
			const auto type = rule.get<std::string>("Type");
			if (!SupportsRule(cfg, type))
				throw RuleFault("InvalidRule");
			if (!DependenciesAvailable(cfg, type))
				throw RuleFault("ConfigurationConflict", true);
			if (!names.insert(rule.get<std::string>("Name")).second)
				throw RuleFault("RuleAlreadyExistent");
			rule = readRule(RuleXml(rule), source(profiles_, cfg.get<std::string>("token")), nullptr);
			if (rule.get<std::string>("Type") == face::Type && !face::ImagesReady(faces_))
				throw RuleFault("ConfigurationConflict", true);
			if (rule.get<std::string>("Type") == lpr::Type && !rule.get<std::string>("IncludeImage").empty() &&
					!lpr::ImagesReady(images_))
				throw RuleFault("ConfigurationConflict", true);
			if (rule.get<std::string>("Type") == counting::Type)
				counters_.try_emplace({cfg.get<std::string>("token"), rule.get<std::string>("Name")}, clock_());
		}
	}
}

AnalyticsRules::Tree AnalyticsRules::Snapshot() const
{
	std::lock_guard lock(mutex_);
	return profiles_;
}
void AnalyticsRules::CommitTrackerSettings(const std::string& token, const Tree& settings,
																					 const std::function<void()>& persist)
{
	std::lock_guard lock(mutex_);
	auto& current = config(profiles_, token);
	auto updated = current;
	updated.put_child(osrv::scene::TrackerSettingsKey, settings);
	persist();
	current.swap(updated);
}
void AnalyticsRules::BindControls(std::shared_ptr<osrv::DetectorControls> controls)
{
	std::lock_guard lock(mutex_);
	controls_ = std::move(controls);
}
AnalyticsRules::Tree AnalyticsRules::DefaultRule(const std::string& token, const std::string& type) const
{
	std::lock_guard lock(mutex_);
	Tree xml;
	xml.put("<xmlattr>.Name", "New rule");
	xml.put("<xmlattr>.Type", type);
	xml.put_child("tt:Parameters", Tree{});
	return readRule(xml, source(profiles_, token), nullptr);
}

AnalyticsRules::Tree AnalyticsRules::RuleXml(const Tree& rule)
{
	if (rule.get<std::string>("Type") == face::Type)
		return face::RuleXml(rule);
	if (rule.get<std::string>("Type") == lpr::Type)
		return lpr::RuleXml(rule);
	if (rule.get<std::string>("Type") == field::Type)
		return field::RuleXml(rule);
	if (rule.get<std::string>("Type") == counting::Type)
		return counting::RuleXml(rule);
	if (rule.get<std::string>("Type") == line::Type)
		return line::RuleXml(rule);
	Tree result, points;
	result.put("<xmlattr>.Name", rule.get<std::string>("Name"));
	result.put("<xmlattr>.Type", rule.get<std::string>("Type"));
	const auto& region = rule.get_child("MotionRegion");
	for (const auto& [_, point] : region.get_child("Polygon"))
	{
		Tree p;
		p.put("<xmlattr>.x", point.get<double>("x"));
		p.put("<xmlattr>.y", point.get<double>("y"));
		points.add_child("tt:Point", p);
	}
	Tree value;
	value.put("<xmlattr>.Armed", region.get<bool>("Armed"));
	value.put("<xmlattr>.Sensitivity", region.get<double>("Sensitivity"));
	value.add_child("tt:Polygon", points);
	result.put("tt:Parameters.tt:ElementItem.<xmlattr>.Name", "MotionRegion");
	result.add_child("tt:Parameters.tt:ElementItem.axt:MotionRegionConfig", value);
	return result;
}

AnalyticsRules::Tree AnalyticsRules::Execute(const std::string& operation, const std::string& xml)
{
	std::lock_guard lock(mutex_);
	try
	{
		auto document = ParseAnalyticsXml(xml);
		if (document.size() != 1 || document.count("s:Envelope") != 1)
			throw RuleFault("InvalidRule");
		const auto& envelope = document.get_child("s:Envelope");
		if (envelope.count("s:Body") != 1 || envelope.get_child("s:Body").size() != 1)
			throw RuleFault("InvalidRule");
		const auto& request = document.get_child("s:Envelope.s:Body.tan:" + operation);
		if (request.count("tan:ConfigurationToken") != 1)
			throw RuleFault("NoConfig");
		bool tokenSeen = false;
		for (const auto& [key, child] : request)
		{
			if (key == "<xmlattr>")
				continue;
			if (key == "tan:ConfigurationToken")
			{
				tokenSeen = true;
				continue;
			}
			if (operation == "GetRuleOptions" && key == "tan:RuleType" && !tokenSeen && request.count(key) == 1)
				continue;
			if ((operation == "CreateRules" || operation == "ModifyRules") && key == "tan:Rule" && tokenSeen)
				continue;
			if (operation == "DeleteRules" && key == "tan:RuleName" && tokenSeen)
				continue;
			throw RuleFault("InvalidRule");
		}
		auto token = request.get<std::string>("tan:ConfigurationToken");
		auto& cfg = config(profiles_, token);
		auto& current = cfg.get_child("rules");
		Tree response;
		if (operation == "GetRules")
		{
			for (const auto& [_, rule] : current)
				response.add_child("tan:Rule", RuleXml(rule));
			return response;
		}
		if (operation == "GetSupportedRules")
		{
			Tree desc;
			desc.put("<xmlattr>.Name", "tt:MotionRegionDetector");
			desc.put("<xmlattr>.fixed", false);
			desc.put("<xmlattr>.maxInstances", 4);
			desc.put("tt:Parameters.tt:ElementItemDescription.<xmlattr>.Name", "MotionRegion");
			desc.put("tt:Parameters.tt:ElementItemDescription.<xmlattr>.Type", "axt:MotionRegionConfig");
			desc.put("tt:Messages.<xmlattr>.IsProperty", true);
			for (const auto& [name, type] : {std::pair{"VideoSource", "tt:ReferenceToken"}, {"RuleName", "xs:string"}})
			{
				Tree item;
				item.put("<xmlattr>.Name", name);
				item.put("<xmlattr>.Type", type);
				desc.add_child("tt:Messages.tt:Source.tt:SimpleItemDescription", item);
			}
			desc.put("tt:Messages.tt:Key", "");
			desc.put("tt:Messages.tt:Data.tt:SimpleItemDescription.<xmlattr>.Name", "State");
			desc.put("tt:Messages.tt:Data.tt:SimpleItemDescription.<xmlattr>.Type", "xs:boolean");
			desc.put("tt:Messages.tt:ParentTopic", Topic);
			response.put("tan:SupportedRules.tt:RuleContentSchemaLocation", "http://www.onvif.org/ver20/analytics/rules.xsd");
			for (const auto& item : {desc, line::Description(), counting::Description(), lpr::Description(),
															face::Description(), field::Description()})
				if (SupportsRule(cfg, item.get<std::string>("<xmlattr>.Name")))
					response.add_child("tan:SupportedRules.tt:RuleDescription", item);
			return response;
		}
		if (operation == "GetRuleOptions")
		{
			auto type = request.get<std::string>("tan:RuleType", "");
			if (!type.empty() && type != "tt:MotionRegionDetector" && type != line::Type && type != counting::Type &&
					type != field::Type && type != lpr::Type && type != face::Type)
				throw RuleFault("RuleNotExistent");
			if (!type.empty() && !SupportsRule(cfg, type))
				throw RuleFault("RuleNotExistent");
			if (type == line::Type)
				return line::Options();
			if (type == face::Type)
				return face::Options();
			if (type == lpr::Type)
				return lpr::Options();
			if (type == field::Type)
				return field::Options();
			if (type == counting::Type)
				return counting::Options();
			Tree options;
			options.put("<xmlattr>.Name", "MotionRegion");
			options.put("<xmlattr>.RuleType", "tt:MotionRegionDetector");
			options.put("<xmlattr>.Type", "axt:MotionRegionConfigOptions");
			const std::string path = "axt:MotionRegionConfigOptions.";
			options.put(path + "<xmlattr>.PTZPresetMotionSupport", false);
			options.put(path + "axt:DisarmSupport", true);
			options.put(path + "axt:PolygonSupport", true);
			options.put(path + "axt:PolygonLimits.tt:Min", 3);
			options.put(path + "axt:PolygonLimits.tt:Max", 8);
			options.put(path + "axt:SingleSensitivitySupport", false);
			options.put(path + "axt:RuleNotification", true);
			if (SupportsRule(cfg, "tt:MotionRegionDetector"))
				response.add_child("tan:RuleOptions", options);
			if (type.empty())
				for (const auto& list : {line::Options(), face::Options(), lpr::Options(), field::Options(), counting::Options()})
					for (const auto& option : list)
						if (SupportsRule(cfg, option.second.get<std::string>("<xmlattr>.RuleType")))
							response.push_back(option);
			return response;
		}
		auto candidate = current;
		std::set<std::string> names;
		std::deque<Message> events;
		std::deque<Message> countEvents;
		std::deque<Message> fieldEvents;
		for (const auto& [key, item] : request)
		{
			if (key == "<xmlattr>" || key == "tan:ConfigurationToken")
				continue;
			bool deleting = operation == "DeleteRules";
			if (key != (deleting ? "tan:RuleName" : "tan:Rule"))
				throw RuleFault("InvalidRule");
			auto name = deleting ? item.data() : item.get<std::string>("<xmlattr>.Name");
			if (!names.insert(name).second)
				throw RuleFault("InvalidRule");
			auto it = std::find_if(candidate.begin(), candidate.end(),
														 [&](const auto& n) { return n.second.template get<std::string>("Name") == name; });
			bool exists = it != candidate.end();
			if (operation == "CreateRules" && exists)
				throw RuleFault("RuleAlreadyExistent");
			if (operation != "CreateRules" && !exists)
				throw RuleFault("RuleNotExistent");
			if (deleting)
			{
				if (it->second.get<std::string>("Type") == "tt:MotionRegionDetector")
					events.push_back(Notification(token, it->second, "Deleted", false));
				if (it->second.get<std::string>("Type") == counting::Type)
					countEvents.push_back(CountNotification(token, it->second, "Deleted", counters_.at({token, name}).count));
				if (it->second.get<std::string>("Type") == field::Type)
				{
					auto state = inside_.find({token, name});
					fieldEvents.push_back(
							FieldNotification(token, it->second, "Deleted", state != inside_.end() && !state->second.empty()));
				}
				candidate.erase(it);
			}
			else
			{
				if (exists && it->second.get<std::string>("Type") != item.get<std::string>("<xmlattr>.Type"))
					throw RuleFault("TypeChangeProhibited", true);
				const auto type = item.get<std::string>("<xmlattr>.Type");
				if (!SupportsRule(cfg, type))
					throw RuleFault("InvalidRule");
				if (!DependenciesAvailable(cfg, type))
					throw RuleFault("ConfigurationConflict", true);
				auto rule = readRule(item, source(profiles_, token), exists ? &it->second : nullptr);
				if (rule.get<std::string>("Type") == face::Type && !face::ImagesReady(faces_))
					throw RuleFault("ConfigurationConflict", true);
				if (rule.get<std::string>("Type") == lpr::Type && !rule.get<std::string>("IncludeImage").empty() &&
						!lpr::ImagesReady(images_))
					throw RuleFault("ConfigurationConflict", true);
				if (exists)
					it->second = rule;
				else
					candidate.push_back({"", rule});
				if (rule.get<std::string>("Type") == field::Type)
					fieldEvents.push_back(FieldNotification(token, rule, exists ? "Changed" : "Initialized", false));
				if (rule.get<std::string>("Type") == "tt:MotionRegionDetector")
					events.push_back(Notification(token, rule, exists ? "Changed" : "Initialized", false));
				if (rule.get<std::string>("Type") == counting::Type)
					countEvents.push_back(CountNotification(token, rule, exists ? "Changed" : "Initialized",
																									exists ? counters_.at({token, name}).count : 0));
			}
		}
		if (names.empty())
			throw RuleFault("InvalidRule");
		if (candidate.size() > 4)
			throw RuleFault("TooManyRules", true);
		// Commit only after validation of the complete batch and successful persistence.
		try
		{
			save_(token, candidate);
		}
		catch (const ConfigValidationError&)
		{
			std::throw_with_nested(RuleFault("ConfigurationConflict", true));
		}
		catch (const std::exception&)
		{
			throw RuleFault("ConfigurationConflict", true);
		}
		current.swap(candidate);
		for (const auto& name : names)
		{
			if (controls_ && (operation == "CreateRules" || operation == "DeleteRules")) controls_->ForgetRule(token, name);
			states_.erase({token, name});
			inside_.erase({token, name});
			std::erase_if(plates_, [&](const auto& entry) {
				return std::get<0>(entry.first) == token && std::get<1>(entry.first) == name;
			});
			std::erase_if(tracks_, [&](const auto& track) {
				return std::get<0>(track.first) == token && std::get<1>(track.first) == name;
			});
		}
		pending_.insert(pending_.end(), events.begin(), events.end());
		pending_fields_.insert(pending_fields_.end(), fieldEvents.begin(), fieldEvents.end());
		for (const auto& event : countEvents)
		{
			const auto& name = event.source_item_descriptions.back().second;
			int value = event.property_operation == "Initialized" ? 0 : counters_.at({token, name}).count;
			counters_.erase({token, name});
			if (event.property_operation != "Deleted")
				counters_.try_emplace({token, name}, clock_(), value);
		}
		pending_counts_.insert(pending_counts_.end(), countEvents.begin(), countEvents.end());
		return response;
	}
	catch (const boost::property_tree::ptree_error&)
	{
		throw RuleFault("InvalidRule");
	}
}

AnalyticsRules::Message AnalyticsRules::Notification(const std::string& token, const Tree& rule,
																										 const std::string& operation, bool state) const
{
	Message msg;
	msg.analytics_configuration = token;
	msg.topic = Topic;
	msg.utc_time = datetime::system_utc_datetime();
	msg.property_operation = operation;
	msg.source_item_descriptions = {{"VideoSource", source(profiles_, token).get<std::string>("SourceToken")},
																	{"RuleName", rule.get<std::string>("Name")}};
	msg.data_name = "State";
	msg.data_value = state ? "true" : "false";
	return msg;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::Synchronize() const
{
	std::lock_guard lock(mutex_);
	std::deque<Message> result;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		for (const auto& [__, rule] : cfg.get_child("rules"))
		{
			if (rule.get<std::string>("Type") != "tt:MotionRegionDetector")
				continue;
			auto token = cfg.get<std::string>("token");
			auto it = states_.find({token, rule.get<std::string>("Name")});
			result.push_back(Notification(token, rule, "Initialized", it != states_.end() && it->second));
		}
	return result;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::Sample(double x, double y, double strength, const std::string& videoSource)
{
	std::lock_guard lock(mutex_);
	auto result = TakePending(pending_, videoSource);
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		for (const auto& [__, rule] : cfg.get_child("rules"))
		{
			if (rule.get<std::string>("Type") != "tt:MotionRegionDetector")
				continue;
			auto token = cfg.get<std::string>("token");
			const auto& configuration = source(profiles_, token);
			if (!videoSource.empty() && configuration.get<std::string>("SourceToken") != videoSource)
				continue;
			const auto& region = rule.get_child("MotionRegion");
			const auto sampleX = videoSource.empty() ? x :
					configuration.get<double>("Bounds.x") + x * configuration.get<double>("Bounds.width");
			const auto sampleY = videoSource.empty() ? y :
					configuration.get<double>("Bounds.y") + y * configuration.get<double>("Bounds.height");
			bool next = region.get<bool>("Armed") && strength > 0 && strength >= 1 - region.get<double>("Sensitivity") &&
									bg::covered_by(Point(sampleX, sampleY), polygon(region.get_child("Polygon")));
			auto& state = states_[{token, rule.get<std::string>("Name")}];
			if (state != next)
				result.push_back(Notification(token, rule, "Changed", next));
			state = next;
		}
	return result;
}

std::vector<osrv::scene::Configuration> AnalyticsRules::TrackerConfigurations(const std::string& videoSource) const
{
	namespace scene = osrv::scene;
	std::vector<scene::Configuration> configurations;
	const Tree empty;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
	{
		auto token = cfg.get<std::string>("token");
		if (!SupportsModule(cfg, scene::ModuleName, true) ||
				source(profiles_, token).get<std::string>("SourceToken") != videoSource)
			continue;
		const auto& settings = cfg.get_child(scene::TrackerSettingsKey, empty);
		scene::TrackerSettings tracker;
		tracker.likelihood = settings.get(scene::ClassificationLikelihood, tracker.likelihood);
		tracker.include_body = settings.get(scene::IncludeBodyDescriptor, tracker.include_body);
		configurations.push_back({std::move(token), tracker});
	}
	return configurations;
}

namespace
{
bool ValidObjectSample(const std::string& objectId, double x, double y)
{
	return !objectId.empty() && objectId.find_first_of(" \t\r\n") == std::string::npos && std::isfinite(x) &&
			std::isfinite(y) && x >= -1 && x <= 1 && y >= -1 && y <= 1;
}

std::string TrackerSampleUtc(utility::counting::Time time)
{
	const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
	return datetime::posix_datetime_to_utc(boost::posix_time::ptime(boost::gregorian::date(1970, 1, 1)) +
																				 boost::posix_time::microseconds(micros));
}
}

std::string AnalyticsRules::PublishTrackedObject(const std::string& videoSource, const std::string& objectId,
																								double x, double y, const std::string& classification,
																								const std::string& utc)
{
	auto configurations = TrackerConfigurations(videoSource);
	if (configurations.empty())
		return objectId;
	namespace scene = osrv::scene;
	return scenes_->Sample(videoSource, configurations, objectId, x, y, utc, classification, {}, {},
												 scene::ModuleName, {}, {}, {},
												 classification == "Human" ? std::optional{scene::SampleHumanBody()} : std::nullopt);
}

void AnalyticsRules::ObserveTrackedObject(const std::string& videoSource, const std::string& objectId,
																				 double x, double y, const std::string& classification)
{
	if (!ValidObjectSample(objectId, x, y))
		return;
	std::lock_guard lock(mutex_);
	PublishTrackedObject(videoSource, objectId, x, y, classification, TrackerSampleUtc(clock_()));
}

std::deque<AnalyticsRules::Message> AnalyticsRules::SampleObject(const std::string& videoSource,
																																 const std::string& objectId, double x, double y,
																																 const std::string& classification)
{
	if (!ValidObjectSample(objectId, x, y))
		return {};
	std::lock_guard lock(mutex_);
	const auto now = clock_();
	const auto utc = TrackerSampleUtc(now);
	const auto sceneId = PublishTrackedObject(videoSource, objectId, x, y, classification, utc);
	auto result = TakePending(pending_counts_, videoSource);
	auto fields = TakePending(pending_fields_, videoSource);
	result.insert(result.end(), std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
	const auto sampleEvents = result.size();
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
	{
		auto token = cfg.get<std::string>("token");
		if (source(profiles_, token).get<std::string>("SourceToken") != videoSource)
			continue;
		for (const auto& [__, rule] : cfg.get_child("rules"))
		{
			if (rule.get<std::string>("Type") == field::Type)
			{
				auto& objects = inside_[{token, rule.get<std::string>("Name")}];
				bool before = !objects.empty();
				if (field::Contains(rule, x, y))
					objects.insert(objectId);
				else
					objects.erase(objectId);
				if (before != !objects.empty())
					result.push_back(FieldNotification(token, rule, "Changed", !objects.empty()));
				continue;
			}
			if (rule.get<std::string>("Type") == counting::Type)
			{
				auto& counter = counters_.at({token, rule.get<std::string>("Name")});
				if (counter.Sample(rule, objectId, {x, y}, now))
					result.push_back(CountNotification(token, rule, "Changed", counter.count));
				continue;
			}
			if (rule.get<std::string>("Type") != line::Type || line::OnLine(rule, {x, y}))
				continue;
			auto key = std::make_tuple(token, rule.get<std::string>("Name"), objectId);
			auto it = tracks_.find(key);
			if (it != tracks_.end() && line::Crossed(rule, it->second, {x, y}))
			{
				Message msg;
				msg.analytics_configuration = token;
				msg.topic = line::Topic;
				msg.utc_time = datetime::system_utc_datetime();
				msg.source_item_descriptions = {
						{"VideoSource", videoSource}, {"AnalyticsConfiguration", token}, {"Rule", rule.get<std::string>("Name")}};
				msg.data_name = "ObjectId";
				msg.data_value = sceneId;
				result.push_back(std::move(msg));
			}
			tracks_[key] = {x, y};
		}
	}
	for (auto index = sampleEvents; index < result.size(); ++index)
		result[index].utc_time = utc;
	return result;
}

void AnalyticsRules::ForgetObject(const std::string& videoSource, const std::string& objectId)
{
	std::lock_guard lock(mutex_);
	auto now = clock_();
	auto micros = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	auto utc = datetime::posix_datetime_to_utc(boost::posix_time::ptime(boost::gregorian::date(1970, 1, 1)) +
																						 boost::posix_time::microseconds(micros));
	const auto pendingStart = pending_fields_.size();
	scenes_->Forget(videoSource, TrackerConfigurations(videoSource), objectId, utc);
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
	{
		auto token = cfg.get<std::string>("token");
		if (source(profiles_, token).get<std::string>("SourceToken") != videoSource)
			continue;
		for (const auto& [__, rule] : cfg.get_child("rules"))
			if (rule.get<std::string>("Type") == field::Type)
			{
				auto& objects = inside_[{token, rule.get<std::string>("Name")}];
				if (objects.erase(objectId) && objects.empty())
					pending_fields_.push_back(FieldNotification(token, rule, "Changed", false));
			}
	}
	for (auto index = pendingStart; index < pending_fields_.size(); ++index)
		pending_fields_[index].utc_time = utc;
	for (auto& [key, counter] : counters_)
		if (source(profiles_, key.first).get<std::string>("SourceToken") == videoSource)
			counter.Forget(objectId);
	std::erase_if(tracks_, [&](const auto& track) {
		return std::get<2>(track.first) == objectId &&
					 source(profiles_, std::get<0>(track.first)).template get<std::string>("SourceToken") == videoSource;
	});
}

AnalyticsRules::Message AnalyticsRules::CountNotification(const std::string& token, const Tree& rule,
																													const std::string& operation, int count) const
{
	Message msg;
	msg.analytics_configuration = token;
	msg.topic = counting::Topic;
	msg.utc_time = datetime::system_utc_datetime();
	msg.property_operation = operation;
	msg.source_item_descriptions = {{"VideoSource", source(profiles_, token).get<std::string>("SourceToken")},
																	{"AnalyticsConfiguration", token},
																	{"Rule", rule.get<std::string>("Name")}};
	msg.data_name = "Count";
	msg.data_value = std::to_string(count);
	return msg;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::SynchronizeCounts() const
{
	std::lock_guard lock(mutex_);
	std::deque<Message> result;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		for (const auto& [__, rule] : cfg.get_child("rules"))
			if (rule.get<std::string>("Type") == counting::Type)
			{
				auto token = cfg.get<std::string>("token");
				result.push_back(
						CountNotification(token, rule, "Initialized", counters_.at({token, rule.get<std::string>("Name")}).count));
			}
	return result;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::TickCounting(const std::string& videoSource)
{
	std::lock_guard lock(mutex_);
	auto result = TakePending(pending_counts_, videoSource);
	auto now = clock_();
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		for (const auto& [__, rule] : cfg.get_child("rules"))
			if (rule.get<std::string>("Type") == counting::Type)
			{
				auto token = cfg.get<std::string>("token");
				if (!videoSource.empty() && source(profiles_, token).get<std::string>("SourceToken") != videoSource)
					continue;
				auto& counter = counters_.at({token, rule.get<std::string>("Name")});
				if (counter.Advance(rule, now))
					result.push_back(CountNotification(token, rule, "Changed", counter.count));
			}
	return result;
}

AnalyticsRules::Message AnalyticsRules::FieldNotification(const std::string& token, const Tree& rule,
																													const std::string& operation, bool inside) const
{
	Message msg;
	msg.analytics_configuration = token;
	msg.topic = field::Topic;
	msg.utc_time = datetime::system_utc_datetime();
	msg.property_operation = operation;
	msg.source_item_descriptions = {{"VideoSource", source(profiles_, token).get<std::string>("SourceToken")},
																	{"AnalyticsConfiguration", token},
																	{"Rule", rule.get<std::string>("Name")}};
	msg.data_name = "IsInside";
	msg.data_value = inside ? "true" : "false";
	return msg;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::SynchronizeFields() const
{
	std::lock_guard lock(mutex_);
	std::deque<Message> result;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		for (const auto& [__, rule] : cfg.get_child("rules"))
			if (rule.get<std::string>("Type") == field::Type)
			{
				auto token = cfg.get<std::string>("token");
				auto it = inside_.find({token, rule.get<std::string>("Name")});
				result.push_back(FieldNotification(token, rule, "Initialized", it != inside_.end() && !it->second.empty()));
			}
	return result;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::TickFields(const std::string& videoSource)
{
	std::lock_guard lock(mutex_);
	return TakePending(pending_fields_, videoSource);
}

osrv::scene::Frame AnalyticsRules::SupportedScene(const std::string& module) const
{
	auto frame = osrv::scene::SampleFrame(scene_images_.empty() ? nullptr : scene_images_.front());
	frame.module = module;
	if (module == osrv::scene::ModuleName)
	{
		frame.objects.resize(1);
		frame.image_object_id.clear();
	}
	else if (module == osrv::scene::FaceModule)
	{
		frame.objects = {
				{"5", -0.55, 0.55, "HumanFace", {}, face_scene_images_.empty() ? nullptr : face_scene_images_.front()}};
		frame.image_object_id = "5";
		frame.objects.front().face = osrv::scene::SampleHumanFace();
	}
	else
	{
		frame.objects.erase(frame.objects.begin());
		osrv::scene::Object vehicle{"4", -0.4, 0.6, "Vehicle"};
		const auto& sample = lpr::TestVehicles().front();
		vehicle.vehicle =
				osrv::scene::Vehicle{sample.vehicleType,		 sample.vehicleBrand,		 sample.vehicleModel,		sample.speed,
														 sample.vehicleColor[0], sample.vehicleColor[1], sample.vehicleColor[2]};
		frame.objects.front().parent = vehicle.id;
		frame.objects.push_back(vehicle);
	}
	return frame;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::SamplePlate(const std::string& videoSource,
																																const lpr::Sample& sample)
{
	std::lock_guard lock(mutex_);
	std::deque<Message> result;
	if ((!images_.empty() && sample.imageIndex >= images_.size()) || sample.plate.empty() || !std::isfinite(sample.x) ||
			!std::isfinite(sample.y) || std::abs(sample.x) > 1 || std::abs(sample.y) > 1 ||
			!std::isfinite(sample.likelihood) || sample.likelihood < 0 || sample.likelihood > 1 ||
			!std::isfinite(sample.width) || sample.width < 0 || sample.width > 100 || !std::isfinite(sample.height) ||
			sample.height < 0 || sample.height > 100 || !std::isfinite(sample.speed) || sample.speed < 0 ||
			(sample.direction != "Left" && sample.direction != "Right" && sample.direction != "Any" &&
			 sample.direction != "Entering" && sample.direction != "Exiting" && sample.direction != "Approaching" &&
			 sample.direction != "Departing") ||
			(sample.vehicleType != "Car" && sample.vehicleType != "Bus" && sample.vehicleType != "Truck" &&
			 sample.vehicleType != "Bicycle" && sample.vehicleType != "Motorcycle") ||
			(sample.location != "Front" && sample.location != "Rear") ||
			std::any_of(
					sample.vehicleColor.begin(), sample.vehicleColor.end(),
					[](int component) { return component < 0 || component > 255; }))
		return result;
	auto now = clock_();
	auto micros = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	auto utc = datetime::posix_datetime_to_utc(boost::posix_time::ptime(boost::gregorian::date(1970, 1, 1)) +
																						 boost::posix_time::microseconds(micros));
	std::vector<osrv::scene::Configuration> configurations;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		if (source(profiles_, cfg.get<std::string>("token")).get<std::string>("SourceToken") == videoSource &&
				SupportsModule(cfg, osrv::scene::LprModule, true))
			configurations.push_back({cfg.get<std::string>("token"), {}});
	// Scene observations precede rule filtering and event throttling. Length-prefix the country to keep IDs unambiguous.
	if (!configurations.empty())
	{
		const auto key = "lpr:" + std::to_string(sample.country.size()) + ":" + sample.country + sample.plate;
		auto vehicleImage = images_.empty()
														? nullptr
														: std::make_shared<const osrv::scene::Image>(images_.at(sample.imageIndex).vehicleUri, "");
		auto parent =
				scenes_->Sample(videoSource, configurations, key + ":vehicle", sample.x, sample.y, utc, "Vehicle", {},
												vehicleImage, osrv::scene::LprModule,
												osrv::scene::Vehicle{sample.vehicleType, sample.vehicleBrand, sample.vehicleModel, sample.speed,
																						 sample.vehicleColor[0], sample.vehicleColor[1], sample.vehicleColor[2]});
		scenes_->Sample(
				videoSource, configurations, key, sample.x, sample.y, utc, "LicensePlate",
				osrv::scene::LicensePlate{sample.plate, sample.country, sample.likelihood, sample.width, sample.height},
				scene_images_.empty() ? nullptr : scene_images_.at(sample.imageIndex), osrv::scene::LprModule, {}, parent);
	}
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
	{
		auto token = cfg.get<std::string>("token");
		if (source(profiles_, token).get<std::string>("SourceToken") != videoSource)
			continue;
		for (const auto& [__, rule] : cfg.get_child("rules"))
		{
			if (rule.get<std::string>("Type") != lpr::Type)
				continue;
			auto& state = plates_[{token, rule.get<std::string>("Name"), sample.country, sample.plate}];
			bool snap = true;
			if (auto points = rule.get_child_optional("SnapLine"))
			{
				Tree line;
				line.put("Direction", "Any");
				line.put_child("Segments", *points);
				snap = state.position && line::Crossed(line, *state.position, {sample.x, sample.y});
				if (!line::OnLine(line, {sample.x, sample.y}))
					state.position = {sample.x, sample.y};
			}
			if (!snap || sample.likelihood < rule.get<double>("Threshold") ||
					sample.likelihood < 1 - rule.get<double>("Sensitivity") || sample.width < rule.get<double>("PlateMinWidth") ||
					sample.width > rule.get<double>("PlateMaxWidth"))
				continue;
			if ((!rule.get<std::string>("Country").empty() && rule.get<std::string>("Country") != sample.country) ||
					(!rule.get<std::string>("PlateLocation").empty() &&
					 rule.get<std::string>("PlateLocation") != sample.location))
				continue;
			if (auto points = rule.get_child_optional("Region"))
			{
				Tree field;
				field.put_child("Field", *points);
				if (!field::Contains(field, sample.x, sample.y))
					continue;
			}
			if (state.last && now - *state.last < std::chrono::seconds(rule.get<int>("EventInterval")))
				continue;
			state.last = now;
			Message msg;
			msg.analytics_configuration = cfg.get<std::string>("token");
			msg.topic = lpr::Topic;
			msg.utc_time = utc;
			msg.source_item_descriptions = {{"VideoSource", videoSource}, {"Rule", rule.get<std::string>("Name")}};
			msg.data_name = "Likelihood";
			msg.data_value = std::to_string(sample.likelihood);
			Tree item;
			item.put("<xmlattr>.Name", "LicensePlateInfo");
			item.put("tt:LicensePlateInfo.tt:PlateNumber", sample.plate);
			if (!sample.country.empty())
				item.put("tt:LicensePlateInfo.tt:CountryCode", sample.country);
			msg.data_element_items.push_back(item);
			msg.data_simple_items = {{"Speed", std::to_string(sample.speed)}, {"Direction", sample.direction}};
			auto element = [&](const std::string& name, const Tree& payload) {
				Tree value;
				value.put("<xmlattr>.Name", name);
				value.add_child("tt:" + name, payload);
				msg.data_element_items.push_back(std::move(value));
			};
			Tree box;
			box.put("<xmlattr>.left", std::max(-1.0, sample.x - sample.width / 100));
			box.put("<xmlattr>.right", std::min(1.0, sample.x + sample.width / 100));
			box.put("<xmlattr>.bottom", std::max(-1.0, sample.y - sample.height / 100));
			box.put("<xmlattr>.top", std::min(1.0, sample.y + sample.height / 100));
			element("BoundingBox", box);
			Tree vehicle;
			vehicle.put("tt:Type", sample.vehicleType);
			vehicle.put("tt:Brand", sample.vehicleBrand);
			vehicle.put("tt:Model", sample.vehicleModel);
			element("VehicleInfo", vehicle);
			auto mode = rule.get<std::string>("IncludeImage");
			if (!mode.empty())
			{
				const auto& images = images_.at(sample.imageIndex);
				msg.data_simple_items.emplace_back("ImageURI", images.plateUri);
				msg.data_simple_items.emplace_back("VehicleImageURI", images.vehicleUri);
				if (mode == "Embedded")
				{
					Tree image;
					image.data() = images.plate.base64;
					element("Image", image);
					image.data() = images.vehicle.base64;
					element("VehicleImage", image);
				}
			}
			result.push_back(std::move(msg));
		}
	}
	return result;
}

std::deque<AnalyticsRules::Message> AnalyticsRules::SampleFace(const std::string& videoSource,
		const face::Sample& sample)
{
	std::lock_guard lock(mutex_);
	std::deque<Message> result;
	if (!face::ImagesReady(faces_) || sample.imageIndex >= faces_.size() || !std::isfinite(sample.likelihood) ||
			sample.likelihood < 0 || sample.likelihood > 1)
		return result;
	auto now = clock_();
	auto micros = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
	auto utc = datetime::posix_datetime_to_utc(boost::posix_time::ptime(boost::gregorian::date(1970, 1, 1)) +
																						 boost::posix_time::microseconds(micros));
	std::vector<osrv::scene::Configuration> configurations;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		if (source(profiles_, cfg.get<std::string>("token")).get<std::string>("SourceToken") == videoSource &&
				SupportsModule(cfg, osrv::scene::FaceModule, true))
			configurations.push_back({cfg.get<std::string>("token"), {}});
	std::string objectId;
	if (!configurations.empty())
		objectId = scenes_->Sample(videoSource, configurations, "face:" + std::to_string(sample.imageIndex), 0, 0.125, utc,
															 "HumanFace", {}, face_scene_images_.at(sample.imageIndex), osrv::scene::FaceModule, {},
															 {}, osrv::scene::SampleHumanFace());
	const auto& image = faces_[sample.imageIndex];
	static constexpr const char* labels[] = {"Whitelisted", "Blacklisted", "Temporary"};
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
	{
		if (source(profiles_, cfg.get<std::string>("token")).get<std::string>("SourceToken") != videoSource)
			continue;
		for (const auto& [__, rule] : cfg.get_child("rules"))
		{
			if (rule.get<std::string>("Type") != face::Type || sample.likelihood < rule.get<double>("Threshold"))
				continue;
			Message msg;
			msg.analytics_configuration = cfg.get<std::string>("token");
			msg.topic = face::Topic;
			msg.utc_time = utc;
			msg.source_item_descriptions = {{"VideoSource", videoSource}, {"Rule", rule.get<std::string>("Name")}};
			msg.data_name = "Likelihood";
			msg.data_value = std::to_string(sample.likelihood);
			msg.data_simple_items = {{"EnrollmentID", "TEST-PERSON-00" + std::to_string(sample.imageIndex + 1)},
															 {"Label", labels[sample.imageIndex]},
															 {"RefImageUri", image.uri}};
			auto element = [&](const std::string& name, const Tree& payload) {
				Tree value;
				value.put("<xmlattr>.Name", name);
				value.add_child("tt:" + name, payload);
				msg.data_element_items.push_back(std::move(value));
			};
			Tree box, id;
			box.put("<xmlattr>.left", -0.45);
			box.put("<xmlattr>.right", 0.45);
			box.put("<xmlattr>.bottom", -0.4);
			box.put("<xmlattr>.top", 0.65);
			element("BoundingBox", box);
			id.put("<xmlattr>.ObjectId", objectId);
			element("ObjectId", id);
			auto mode = rule.get<std::string>("IncludeImage");
			if (!mode.empty())
			{
				msg.data_simple_items.emplace_back("ImageUri", image.uri);
				if (mode == "Embedded")
				{
					Tree binary;
					binary.data() = image.image.base64;
					element("Image", binary);
				}
			}
			result.push_back(std::move(msg));
		}
	}
	return result;
}

std::vector<std::string> AnalyticsRules::VideoSources() const
{
	std::lock_guard lock(mutex_);
	std::set<std::string> tokens;
	for (const auto& [_, cfg] : profiles_.get_child("Analytics"))
		tokens.insert(source(profiles_, cfg.get<std::string>("token")).get<std::string>("SourceToken"));
	return {tokens.begin(), tokens.end()};
}
} // namespace utility
