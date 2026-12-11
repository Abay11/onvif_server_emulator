#include "CustomDetector.h"
#include "ChannelTopology.h"
#include "ConfigValidation.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <glib.h>
#include <set>
#include <string_view>

namespace osrv::event
{
namespace
{
using Tree = boost::property_tree::ptree;
const Tree Empty;

std::string XmlText(const std::string& value, const std::string& path)
{
	if (!g_utf8_validate(value.data(), value.size(), nullptr))
		CustomDetectorError(path, "Expected valid UTF-8 text");
	for (const char* ch = value.c_str(); *ch; ch = g_utf8_next_char(ch))
	{
		const auto code = g_utf8_get_char(ch);
		if ((code < 0x20 && code != 9 && code != 10 && code != 13) || code == 0xfffe || code == 0xffff)
			CustomDetectorError(path, "Text contains a character unavailable in XML 1.0");
	}
	return value;
}

template <typename Number> Number ParseNumber(std::string_view text, const std::string& path, const char* message)
{
	Number number{};
	if (text.starts_with('+') && text.size() > 1 && text[1] != '-')
		text.remove_prefix(1);
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
	if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(number))
		CustomDetectorError(path, message);
	return number;
}

DetectorValue ParseValue(const Tree& field, const std::string& key, const std::string& type, const std::string& path)
{
	const auto node = key.empty() ? boost::optional<const Tree&>(field) : field.get_child_optional(key);
	const auto fieldPath = key.empty() ? path : path + "/" + key;
	if (!node || !node->empty())
		CustomDetectorError(fieldPath, "Expected a scalar value");
	const auto& value = node->data();
	if (type == "int")
		return ParseNumber<std::int32_t>(value, fieldPath, "Expected a signed 32-bit integer");
	if (type == "double")
		return ParseNumber<double>(value, fieldPath, "Expected a finite double");
	if (type == "boolean")
	{
		if (value == "true" || value == "1")
			return true;
		if (value == "false" || value == "0")
			return false;
		CustomDetectorError(fieldPath, "Expected true, false, 1 or 0");
	}
	return XmlText(value, fieldPath);
}

CustomDataField ReadData(const Tree& field, std::string name, const std::string& path)
{
	CustomDataField result;
	result.name = std::move(name);
	const auto type = field.get<std::string>("Type", "");
	if (type != "int" && type != "double" && type != "boolean" && type != "string")
		CustomDetectorError(path + "/Type", "Select int, double, boolean or string");
	const auto mode = field.get<std::string>("Mode", "");
	if (mode == "fixed")
		result.values.push_back(ParseValue(field, "Value", type, path));
	else if (mode == "range" && (type == "int" || type == "double"))
	{
		result.bounds = {ParseValue(field, "Min", type, path), ParseValue(field, "Max", type, path)};
		if (result.bounds.first > result.bounds.second)
			CustomDetectorError(path + "/Max", "Maximum must be at least the minimum");
	}
	else if (mode == "set" && (type == "boolean" || type == "string"))
	{
		for (const auto& [key, value] : field.get_child("Values", Empty))
		{
			if (!key.empty())
				CustomDetectorError(path + "/Values", "Expected an array of allowed values");
			result.values.push_back(ParseValue(value, "", type, path + "/Values/" + std::to_string(result.values.size())));
		}
		if (result.values.empty())
			CustomDetectorError(path + "/Values", "Enter at least one allowed value");
	}
	else
		CustomDetectorError(path + "/Mode", "Select a value mode supported by the field type");
	return result;
}
} // namespace

void CustomDetectorError(const std::string& path, const std::string& message)
{
	Tree issues, issue;
	issue.put("file", "event.config");
	issue.put("path", path);
	issue.put("message", message);
	issues.push_back({"", std::move(issue)});
	throw utility::ConfigValidationError(std::move(issues));
}

const char* CustomSourceField::XsdType() const
{
	return kind == "videoSource" || kind == "analytics" ? "tt:ReferenceToken" : "xs:string";
}

const char* CustomDataField::XsdType() const
{
	const auto& value = values.empty() ? bounds.first : values.front();
	return std::visit(
			[](const auto& item) {
				using Type = std::decay_t<decltype(item)>;
				if constexpr (std::is_same_v<Type, std::int32_t>)
					return "xs:int";
				if constexpr (std::is_same_v<Type, double>)
					return "xs:double";
				if constexpr (std::is_same_v<Type, bool>)
					return "xs:boolean";
				return "xs:string";
			},
			value);
}

std::string CustomDataField::Sample(std::mt19937& random) const
{
	DetectorValue value;
	if (!values.empty())
		value = values[std::uniform_int_distribution<std::size_t>(0, values.size() - 1)(random)];
	else if (bounds.first == bounds.second)
		value = bounds.first;
	else if (const auto* lower = std::get_if<std::int32_t>(&bounds.first))
		value = std::uniform_int_distribution<std::int32_t>(*lower, std::get<std::int32_t>(bounds.second))(random);
	else
	{
		// Interpolation avoids overflow when the distance between two finite bounds is infinite.
		const auto unit = std::uniform_int_distribution<std::uint64_t>(0, 1ULL << 53)(random);
		value = std::lerp(std::get<double>(bounds.first), std::get<double>(bounds.second), std::ldexp(double(unit), -53));
	}
	return std::visit(
			[](const auto& item) -> std::string {
				using Type = std::decay_t<decltype(item)>;
				if constexpr (std::is_same_v<Type, std::string>)
					return item;
				else if constexpr (std::is_same_v<Type, bool>)
					return item ? "true" : "false";
				else
				{
					char buffer[64];
					const auto result = std::to_chars(buffer, buffer + sizeof(buffer), item);
					return {buffer, result.ptr};
				}
			},
			value);
}

CustomDetector ReadCustomDetector(const Tree& definition, const std::string& path, const std::string& prefix)
{
	CustomDetector detector;
	detector.id = definition.get<std::string>("Id");
	detector.enabled = definition.get<bool>("Enabled", true);
	detector.automatic = definition.get<bool>("AutoGenerateEvents", false);
	detector.interval = definition.get<int>("EventGenerationTimeout", 30);
	XmlText(definition.get<std::string>("Name"), path + "/Name");
	auto readFields = [&](const std::string& list, auto read) {
		std::size_t index = 0;
		std::set<std::string> names;
		for (const auto& [_, field] : definition.get_child(list, Empty))
		{
			const auto fieldPath = path + "/" + list + "/" + std::to_string(index++);
			const auto name = field.get<std::string>("Name", "");
			if (!IsNCName(name) || !names.insert(name).second)
				CustomDetectorError(fieldPath + "/Name", "Enter a unique XML local name");
			read(field, prefix + ':' + name, fieldPath);
		}
	};
	readFields("Source", [&](const Tree& field, std::string name, const std::string& fieldPath) {
		CustomSourceField source{std::move(name), field.get<std::string>("Kind"),
														 XmlText(field.get<std::string>("Value"), fieldPath + "/Value"),
														 field.get<std::string>("VideoSource", ""), field.get<std::string>("Configuration", "")};
		const bool configuration = source.kind == "rule";
		const bool video = configuration || source.kind == "analytics";
		if (configuration != !source.configuration.empty() || (video && source.videoSource.empty()) ||
				(!video && !source.videoSource.empty()))
			CustomDetectorError(fieldPath, "Select a source with the required video and analytics context");
		detector.source.push_back(std::move(source));
	});
	readFields("Data", [&](const Tree& field, std::string name, const std::string& fieldPath) {
		detector.data.push_back(ReadData(field, std::move(name), fieldPath));
	});
	return detector;
}

ChannelSources CustomChannelSources(const utility::media::ChannelTopology& topology)
{
	ChannelSources channels;
	for (const auto& [_, item] : topology.Channels())
	{
		const auto token = item.get<std::string>("token");
		channels.emplace(token,
										 std::pair{item.get<std::string>("videoSource.token"), item.get<std::string>("name", token)});
	}
	return channels;
}

std::vector<CustomSourceChoice> CustomSourceChoices(const ChannelSources& channels, const Tree& analytics)
{
	std::vector<CustomSourceChoice> choices;
	std::set<std::string> videoSources;
	for (const auto& [channel, source] : channels)
	{
		choices.push_back({{"", "channel", channel, source.first, ""}, source.second + " (" + channel + ")"});
		videoSources.insert(source.first);
	}
	for (const auto& [_, source] : analytics.get_child("VideoSource", Empty))
		videoSources.insert(source.get<std::string>("SourceToken"));
	for (const auto& token : videoSources)
		choices.push_back({{"", "videoSource", token, token, ""}, token});

	std::map<std::string, std::set<std::string>> compatible;
	for (const auto& [_, source] : analytics.get_child("VideoSource", Empty))
		for (const auto& [__, config] : source.get_child("CompatibleAnalyticsConfigurations", Empty))
			compatible[config.data()].insert(source.get<std::string>("SourceToken"));
	for (const auto& [_, config] : analytics.get_child("Analytics", Empty))
	{
		const auto token = config.get<std::string>("token");
		for (const auto& video : compatible[token])
		{
			const auto context = config.get<std::string>("Name", token) + " (" + token + ", " + video + ")";
			choices.push_back({{"", "analytics", token, video, token}, context});
			for (const auto& [__, rule] : config.get_child("rules", Empty))
			{
				const auto name = rule.get<std::string>("Name");
				choices.push_back({{"", "rule", name, video, token}, name + " · " + context});
			}
		}
	}
	return choices;
}

NotificationMessage ResolveCustomSources(const CustomDetector& detector, const std::vector<CustomSourceChoice>& choices,
																				 const std::string& path, bool allowMissing)
{
	NotificationMessage message;
	message.topic = detector.topic;
	for (std::size_t index = 0; index < detector.source.size(); ++index)
	{
		const auto& field = detector.source[index];
		const auto fieldPath = path + "/Source/" + std::to_string(index) + "/Value";
		if (field.kind != "fixed")
		{
			const auto choice = std::ranges::find_if(choices, [&](const auto& candidate) {
				const auto& binding = candidate.binding;
				return field.kind == binding.kind && field.value == binding.value &&
							 (field.videoSource.empty() || field.videoSource == binding.videoSource) &&
							 (field.configuration.empty() || field.configuration == binding.configuration);
			});
			if (choice == choices.end())
			{
				if (allowMissing)
					continue;
				CustomDetectorError(fieldPath, "Selected source is no longer available. Choose an active source.");
			}
			const auto& binding = choice->binding;
			if (!message.video_source.empty() && message.video_source != binding.videoSource)
				CustomDetectorError(fieldPath, "Source fields refer to different video sources");
			if (!binding.configuration.empty() && !message.analytics_configuration.empty() &&
					message.analytics_configuration != binding.configuration)
				CustomDetectorError(fieldPath, "Source fields refer to different analytics configurations");
			message.video_source = binding.videoSource;
			if (!binding.configuration.empty())
				message.analytics_configuration = binding.configuration;
		}
		message.source_item_descriptions.emplace_back(field.name, field.value);
	}
	return message;
}
} // namespace osrv::event
