#include "OsdUi.h"

#include "../utility/ChannelTopology.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/OsdCatalog.h"

#include <algorithm>
#include <boost/property_tree/ptree.hpp>
#include <format>
#include <functional>
#include <initializer_list>
#include <map>
#include <ranges>
#include <vector>

namespace osrv::web
{
namespace
{
using Tree = boost::property_tree::ptree;
using Manager = utility::media::MediaProfilesManager;

std::string Quote(std::string_view value)
{
	std::string result = "\"";
	for (const unsigned char character : value)
	{
		if (character < 32)
			result += std::format("\\u{:04x}", static_cast<unsigned>(character));
		else
		{
			if (character == '"' || character == '\\')
				result += '\\';
			result += static_cast<char>(character);
		}
	}
	return result + '"';
}

std::string Array(const auto& values, const auto& encode)
{
	std::string result = "[";
	for (const auto& value : values)
	{
		if (result.size() > 1)
			result += ',';
		result += encode(value);
	}
	return result + ']';
}

std::string Named(std::string_view token, std::string_view name)
{
	return std::format(R"({{"token":{},"name":{}}})", Quote(token), Quote(name));
}

std::string Channels(const Manager& manager)
{
	const auto* topology = manager.Topology();
	if (!topology)
		return "[]";
	std::map<std::string, std::vector<std::string>> sources;
	const auto& media = manager.ReaderWriter()->ConfigsTree();
	for (const auto& [_, source] : media.get_child("VideoSource"))
	{
		const auto token = source.get<std::string>("token");
		std::vector<std::string> profiles;
		for (const auto& profileToken : manager.ReferencingProfiles("VideoSource", token))
		{
			const auto& profile = manager.GetProfileByToken(profileToken);
			if (!profile.get<std::string>("VideoEncoder", "").empty())
				profiles.push_back(Named(profileToken, profile.get<std::string>("Name", profileToken)));
		}
		auto definition = Named(token, source.get<std::string>("Name", token));
		definition.pop_back();
		definition += R"(,"profiles":)" + Array(profiles, std::identity{}) + '}';
		sources[std::string(topology->Owner("VideoSource", token))].push_back(std::move(definition));
	}
	return Array(topology->Channels(), [&](const auto& entry) {
		const auto token = entry.second.template get<std::string>("token");
		auto definition = Named(token, entry.second.template get<std::string>("name", token));
		definition.pop_back();
		return definition + R"(,"sources":)" + Array(sources[token], std::identity{}) + '}';
	});
}

std::string PortJson(const osd::PortBinding& port)
{
	return std::format(R"({{"kind":{},"token":{}}})", Quote(osd::PortKindName(port.kind)), Quote(port.token));
}

std::string Options(const osd::Catalog& catalog)
{
	return std::format(
			R"({{"positions":{},"coordinates":[{},{}],"textTypes":{},"dateFormats":{},"timeFormats":{},)"
			R"("fontSizes":[{},{}],"families":[{}],"rgb":[{},{}],"transparency":[0,{}],"fields":{},"ports":{},"images":{},)"
			R"("limits":{{"total":{},"text":{},"image":{}}}}})",
			Array(osd::Positions, Quote), osd::MinPosition, osd::MaxPosition, Array(osd::TextTypes, Quote),
			Array(osd::DateFormats, Quote), Array(osd::TimeFormats, Quote), osd::MinFontSize, osd::MaxFontSize,
			Quote(osd::FontFamily), osd::MinRgb, osd::MaxRgb, osd::MaxTransparency, Array(osd::Fields, Quote),
			Array(catalog.Ports(), PortJson), Array(catalog.Assets() | std::views::keys, Quote), osd::MaxTotal, osd::MaxText, catalog.ImageLimit());
}

std::string ColorJson(const osd::Color& color)
{
	return std::format(R"({{"red":{},"green":{},"blue":{},"transparency":{}}})", color.red, color.green, color.blue,
										 color.transparency);
}

std::string OverlayJson(const osd::Overlay& overlay)
{
	auto item = std::format(R"({{"token":{},"position":{},"x":{},"y":{})", Quote(overlay.token), Quote(overlay.position),
													overlay.x, overlay.y);
	if (!overlay.image.empty())
		return item + R"(,"image":)" + Quote(overlay.image) + '}';
	return item + std::format(R"(,"textType":{},"text":{},"dateFormat":{},"timeFormat":{},"fontSize":{},"foreground":{},)"
														R"("background":{},"family":{},"fields":{},"ports":{}}})",
														Quote(overlay.textType), Quote(overlay.text), Quote(overlay.dateFormat),
														Quote(overlay.timeFormat), overlay.fontSize, ColorJson(overlay.foreground),
														ColorJson(overlay.background), Quote(overlay.family), Array(overlay.fields, Quote), Array(overlay.ports, PortJson));
}

std::string Usage(const osd::Catalog::List& overlays)
{
	std::map<std::string, unsigned> counts;
	for (const auto& overlay : overlays)
		++counts[overlay.image.empty() ? overlay.textType : "Image"];
	std::string types = "{";
	for (const auto& [type, count] : counts)
	{
		if (types.size() > 1)
			types += ',';
		types += Quote(type) + ':' + std::to_string(count);
	}
	return std::format(R"({{"total":{},"types":{}}})", overlays.size(), types + '}');
}

void RequireSource(const Manager& manager, std::string_view source)
{
	try
	{
		manager.GetConfigByToken(source, "VideoSource");
	}
	catch (const no_config&)
	{
		throw osd::Error(osd::Fault::NoConfig, "Unknown video source configuration");
	}
}

template <typename T = std::string> T Field(const Tree& tree, const char* key)
{
	const auto& value = tree.get_child(key);
	if (!value.empty() || tree.count(key) != 1)
		throw std::invalid_argument(std::string("Invalid OSD field: ") + key);
	return value.get_value<T>();
}

void CheckKeys(const Tree& tree, std::initializer_list<std::string_view> allowed)
{
	if (!tree.data().empty())
		throw std::invalid_argument("Expected an OSD settings object");
	for (const auto& [key, _] : tree)
		if (std::ranges::find(allowed, key) == allowed.end() || tree.count(key) != 1)
			throw std::invalid_argument("Unexpected or repeated OSD field: " + key);
}

osd::Color ReadColor(const Tree& tree)
{
	CheckKeys(tree, {"red", "green", "blue", "transparency"});
	return {Field<double>(tree, "red"), Field<double>(tree, "green"), Field<double>(tree, "blue"),
					Field<int>(tree, "transparency")};
}

osd::Overlay ReadOverlay(const Tree& tree, const std::string& source)
{
	osd::Overlay overlay;
	overlay.source = source;
	overlay.position = Field(tree, "position");
	if (overlay.position == "Custom")
	{
		overlay.x = Field<double>(tree, "x");
		overlay.y = Field<double>(tree, "y");
	}
	else if (tree.count("x") || tree.count("y"))
		throw std::invalid_argument("Coordinates require a Custom OSD position");
	if (tree.count("image"))
	{
		CheckKeys(tree, {"position", "x", "y", "image"});
		overlay.image = Field(tree, "image");
		if (overlay.image.empty())
			throw std::invalid_argument("Select an installed OSD image");
		return overlay;
	}
	CheckKeys(tree, {"position", "x", "y", "textType", "fontSize", "family", "foreground", "background", "dateFormat",
									 "timeFormat", "text", "fields", "ports"});
	overlay.textType = Field(tree, "textType");
	overlay.fontSize = Field<int>(tree, "fontSize");
	overlay.family = Field(tree, "family");
	overlay.foreground = ReadColor(tree.get_child("foreground"));
	overlay.background = ReadColor(tree.get_child("background"));
	if (overlay.textType == "Date" || overlay.textType == "DateAndTime")
		overlay.dateFormat = Field(tree, "dateFormat");
	if (overlay.textType == "Time" || overlay.textType == "DateAndTime")
		overlay.timeFormat = Field(tree, "timeFormat");
	if (overlay.textType == "Plain")
	{
		overlay.text = Field(tree, "text");
		const auto& fields = tree.get_child("fields");
		if (!fields.data().empty() || tree.count("fields") != 1)
			throw std::invalid_argument("Expected an ordered array of OSD fields");
		for (const auto& [key, field] : fields)
		{
			if (!key.empty() || !field.empty())
				throw std::invalid_argument("Expected an ordered array of OSD fields");
			overlay.fields.push_back(field.data());
		}
		if (const auto ports = tree.get_child_optional("ports"))
		{
			if (!ports->data().empty())
				throw std::invalid_argument("Expected an ordered array of device I/O ports");
			for (const auto& [key, port] : *ports)
			{
				if (!key.empty())
					throw std::invalid_argument("Expected an ordered array of device I/O ports");
				CheckKeys(port, {"kind", "token"});
				overlay.ports.push_back({osd::ParsePortKind(Field(port, "kind")), Field(port, "token")});
			}
		}
	}
	else if (tree.count("text") || tree.count("fields") || tree.count("ports"))
		throw std::invalid_argument("Literal text and dynamic fields require a Plain OSD");
	return overlay;
}
} // namespace

std::string ReadOsd(const Manager& manager, const osd::Catalog& catalog, std::optional<std::string_view> source)
{
	const auto lock = manager.Lock();
	if (!source)
		return R"({"channels":)" + Channels(manager) + '}';
	RequireSource(manager, *source);
	const auto state = catalog.ReadSource(*source);
	return std::format(R"({{"source":{},"revision":{},"overlays":{},"options":{},"usage":{}}})", Quote(*source),
										 Quote(state.revision), Array(state.overlays, OverlayJson), Options(catalog),
										 Usage(state.overlays));
}

std::string ChangeOsd(const Manager& manager, osd::Catalog& catalog, const Tree& command)
{
	const auto source = Field(command, "source");
	const auto revision = Field(command, "revision");
	const auto action = Field(command, "action");
	const auto lock = manager.Lock();
	RequireSource(manager, source);
	if (action == "delete")
	{
		CheckKeys(command, {"action", "source", "revision", "token"});
		catalog.Delete(Field(command, "token"), osd::Catalog::SourceRevision{source, revision});
	}
	else if (action == "create" || action == "update")
	{
		if (action == "create")
			CheckKeys(command, {"action", "source", "revision", "overlay"});
		else
			CheckKeys(command, {"action", "source", "revision", "token", "overlay"});
		const auto& draft = command.get_child("overlay");
		auto overlay = ReadOverlay(draft, source);
		if (action == "create")
			return R"({"token":)" + Quote(catalog.Create(std::move(overlay), revision)) + '}';
		overlay.token = Field(command, "token");
		catalog.Set(std::move(overlay), false, false, revision, !draft.count("ports"));
	}
	else
		throw std::invalid_argument("Expected create, update or delete");
	return R"({"status":"saved"})";
}
} // namespace osrv::web
