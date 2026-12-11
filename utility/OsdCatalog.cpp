#include "OsdCatalog.h"

#include "ConfigValidation.h"
#include "DeviceIo.h"
#include "MediaProfilesManager.h"

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <glib.h>
#include <limits>
#include <set>
#include <sstream>

namespace osrv::osd
{
namespace
{
namespace fs = std::filesystem;
using Tree = boost::property_tree::ptree;
using utility::media::ConfigsReaderWriter;
constexpr auto SeedFile = "osd.config";
constexpr auto StateFile = "osd_state.json";
constexpr unsigned MaxAssetBytes = 2 * 1024 * 1024;

std::optional<Tree> Read(const fs::path& path)
{
	if (!fs::exists(fs::symlink_status(path)))
		return {};
	if (!fs::is_regular_file(path))
		throw std::runtime_error("Invalid OSD configuration file: " + path.string());
	std::ifstream input(path, std::ios::binary);
	if (!input)
		throw std::runtime_error("Cannot read " + path.string());
	std::string bytes{std::istreambuf_iterator<char>(input), {}};
	utility::ValidateConfig(path.filename().string(), bytes);
	std::istringstream json(bytes);
	Tree result;
	boost::property_tree::read_json(json, result);
	return result;
}

Color ReadColor(const Tree& tree)
{
	return {tree.get<double>("red"), tree.get<double>("green"), tree.get<double>("blue"),
					tree.get<int>("transparency", 0)};
}

Overlay ReadOverlay(const Tree& tree)
{
	Overlay result;
	result.token = tree.get<std::string>("token", "");
	result.source = tree.get<std::string>("source");
	result.position = tree.get<std::string>("position", result.position);
	result.x = tree.get<double>("x", 0);
	result.y = tree.get<double>("y", 0);
	result.image = tree.get<std::string>("image", "");
	result.textType = tree.get<std::string>("textType", result.textType);
	result.text = tree.get<std::string>("text", "");
	result.dateFormat = tree.get<std::string>("dateFormat", result.dateFormat);
	result.timeFormat = tree.get<std::string>("timeFormat", result.timeFormat);
	result.fontSize = tree.get<int>("fontSize", result.fontSize);
	if (auto color = tree.get_child_optional("foreground"))
		result.foreground = ReadColor(*color);
	if (auto color = tree.get_child_optional("background"))
		result.background = ReadColor(*color);
	result.family = tree.get<std::string>("family", result.family);
	if (auto fields = tree.get_child_optional("fields"))
		for (const auto& [_, field] : *fields)
			result.fields.push_back(field.data());
	if (auto ports = tree.get_child_optional("ports"))
		for (const auto& [_, port] : *ports)
			result.ports.push_back({ParsePortKind(port.get<std::string>("kind")), port.get<std::string>("token")});
	return result;
}

Tree WriteColor(const Color& color)
{
	Tree tree;
	tree.put("red", color.red);
	tree.put("green", color.green);
	tree.put("blue", color.blue);
	tree.put("transparency", color.transparency);
	return tree;
}

Tree WriteOverlay(const Overlay& overlay)
{
	Tree tree;
	tree.put("token", overlay.token);
	tree.put("source", overlay.source);
	tree.put("position", overlay.position);
	if (overlay.position == "Custom")
	{
		tree.put("x", overlay.x);
		tree.put("y", overlay.y);
	}
	if (!overlay.image.empty())
	{
		tree.put("image", overlay.image);
		return tree;
	}
	tree.put("textType", overlay.textType);
	tree.put("text", overlay.text);
	tree.put("dateFormat", overlay.dateFormat);
	tree.put("timeFormat", overlay.timeFormat);
	tree.put("fontSize", overlay.fontSize);
	tree.put_child("foreground", WriteColor(overlay.foreground));
	tree.put_child("background", WriteColor(overlay.background));
	tree.put("family", overlay.family);
	Tree fields;
	for (const auto& field : overlay.fields)
		fields.push_back({"", Tree(field)});
	if (!fields.empty())
		tree.put_child("fields", fields);
	Tree ports;
	for (const auto& port : overlay.ports)
	{
		Tree item;
		item.put("kind", PortKindName(port.kind));
		item.put("token", port.token);
		ports.push_back({"", std::move(item)});
	}
	if (!ports.empty())
		tree.put_child("ports", ports);
	return tree;
}

Asset LoadPng(const fs::path& dir, const std::string& filename)
{
	const auto path = dir / filename;
	if (!fs::is_regular_file(path) || fs::canonical(path).parent_path() != fs::canonical(dir) ||
			fs::file_size(path) > MaxAssetBytes)
		throw std::runtime_error("Invalid local OSD PNG: " + filename);
	std::ifstream input(path, std::ios::binary);
	Asset asset;
	asset.png.resize(MaxAssetBytes + 1);
	input.read(asset.png.data(), asset.png.size());
	if (input.bad())
		throw std::runtime_error("Cannot read OSD PNG: " + filename);
	asset.png.resize(input.gcount());
	const auto* bytes = reinterpret_cast<const unsigned char*>(asset.png.data());
	auto dimension = [](const unsigned char* data) {
		return (unsigned(data[0]) << 24) | (unsigned(data[1]) << 16) | (unsigned(data[2]) << 8) | data[3];
	};
	if (asset.png.size() < 33 || asset.png.size() > MaxAssetBytes || std::memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) ||
			std::memcmp(bytes + 12, "IHDR", 4) || dimension(bytes + 16) > 1024 || dimension(bytes + 20) > 1024)
		throw std::runtime_error("Invalid OSD PNG dimensions or signature: " + filename);
	std::string_view remaining(asset.png);
	asset.surface = {cairo_image_surface_create_from_png_stream(
											 +[](void* data, unsigned char* output, unsigned size) {
												 auto& remaining = *static_cast<std::string_view*>(data);
												 if (remaining.size() < size)
													 return CAIRO_STATUS_READ_ERROR;
												 std::memcpy(output, remaining.data(), size);
												 remaining.remove_prefix(size);
												 return CAIRO_STATUS_SUCCESS;
											 },
											 &remaining),
									 cairo_surface_destroy};
	if (cairo_surface_status(asset.surface.get()) != CAIRO_STATUS_SUCCESS)
		throw std::runtime_error("Cannot decode OSD PNG: " + filename);
	return asset;
}

bool Includes(const auto& values, std::string_view value)
{
	return std::ranges::find(values, value) != std::ranges::end(values);
}

bool InRange(double value, double minimum, double maximum)
{
	return std::isfinite(value) && value >= minimum && value <= maximum;
}

bool ValidColor(const Color& color)
{
	return InRange(color.red, MinRgb, MaxRgb) && InRange(color.green, MinRgb, MaxRgb) &&
				 InRange(color.blue, MinRgb, MaxRgb) &&
				 InRange(color.transparency, 0, MaxTransparency);
}

bool ValidXmlText(const std::string& value)
{
	if (!g_utf8_validate(value.data(), value.size(), nullptr))
		return false;
	for (const char* cursor = value.c_str(); *cursor; cursor = g_utf8_next_char(cursor))
	{
		const auto code = g_utf8_get_char(cursor);
		if ((code < 32 && code != '\t' && code != '\r' && code != '\n') || code == 0xfffe || code == 0xffff)
			return false;
	}
	return true;
}

std::string Token(unsigned id)
{
	return "OSD" + std::to_string(id);
}
} // namespace

std::string_view PortKindName(PortKind kind)
{
	return kind == PortKind::DigitalInput ? "DigitalInput" : "RelayOutput";
}

PortKind ParsePortKind(std::string_view name)
{
	if (name == "DigitalInput")
		return PortKind::DigitalInput;
	if (name == "RelayOutput")
		return PortKind::RelayOutput;
	throw Error(Fault::ConfigModify, "Unknown device I/O port kind");
}

Catalog::Catalog(const fs::path& directory, const std::string& advertisedBase,
		std::shared_ptr<device_io::Controller> io)
		: path_(directory / StateFile), advertisedBase_(advertisedBase), io_(std::move(io)),
			revisionPrefix_(boost::uuids::to_string(boost::uuids::random_generator()()))
{
	if (advertisedBase_.ends_with('/'))
		advertisedBase_.pop_back();
	const auto seed = Read(directory / SeedFile);
	if (seed)
		for (const auto& [id, file] : seed->get_child("assets"))
			assets_.emplace(id, LoadPng(directory / "osd_images", file.data()));

	List initial;
	if (const auto saved = Read(path_))
	{
		nextToken_ = saved->get<unsigned>("nextToken");
		for (const auto& [_, entry] : saved->get_child("overlays"))
		{
			auto overlay = ReadOverlay(entry);
			const auto digits = std::string_view(overlay.token).substr(3);
			unsigned id{};
			const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), id);
			if (error != std::errc{} || end != digits.end() || id == 0 || id >= nextToken_)
				throw Error(Fault::ConfigModify, "Invalid saved OSD token");
			initial.push_back(std::move(overlay));
		}
	}
	else if (seed)
	{
		for (const auto& [_, entry] : seed->get_child("overlays"))
		{
			auto overlay = ReadOverlay(entry);
			overlay.token = Token(nextToken_++);
			ValidatePorts(overlay);
			initial.push_back(std::move(overlay));
		}
	}
	Validate(initial);
	current_ = std::make_shared<const List>(std::move(initial));
}

std::shared_ptr<const device_io::Snapshot> Catalog::ReadIo() const
{
	return io_ ? io_->GetSnapshot() : nullptr;
}

std::vector<PortBinding> Catalog::Ports() const
{
	std::vector<PortBinding> result;
	if (const auto state = ReadIo())
	{
		for (const auto& port : state->inputs)
			result.push_back({PortKind::DigitalInput, port.token});
		for (const auto& port : state->relays)
			result.push_back({PortKind::RelayOutput, port.token});
	}
	return result;
}

std::shared_ptr<const Catalog::List> Catalog::Snapshot() const
{
	return current_.load();
}

Catalog::SourceState Catalog::ReadSource(std::string_view source) const
{
	const std::lock_guard lock(mutex_);
	SourceState result{{}, Revision(source)};
	const auto current = Snapshot();
	std::copy_if(current->begin(), current->end(), std::back_inserter(result.overlays),
							 [source](const Overlay& overlay) { return overlay.source == source; });
	return result;
}

std::string Catalog::Revision(std::string_view source) const
{
	const auto entry = revisions_.find(source);
	return revisionPrefix_ + ":" + std::to_string(entry == revisions_.end() ? 0 : entry->second) + ":" +
				 std::string(source);
}

void Catalog::CheckRevision(std::string_view source, std::optional<std::string_view> expected) const
{
	if (expected && *expected != Revision(source))
		throw Error(Fault::Conflict, "OSDs changed. Review the current overlays before saving.");
}

std::string Catalog::ImageUri(std::string_view id) const
{
	return advertisedBase_ + std::string(ImagePath) + std::string(id);
}

std::string Catalog::ImageId(std::string_view uri) const
{
	for (const auto& [id, asset] : assets_)
		if (ImageUri(id) == uri)
			return id;
	throw Error(Fault::ConfigModify, "Image URI is outside the configured OSD catalog");
}

void Catalog::Validate(const List& candidate) const
{
	std::map<std::string, std::map<std::string, int>> counts;
	std::map<std::string, int> totals;
	std::set<std::string> tokens;
	for (const auto& overlay : candidate)
	{
		if (!tokens.insert(overlay.token).second || overlay.source.empty() || overlay.source.size() > 64 ||
				!Includes(Positions, overlay.position) || !InRange(overlay.x, MinPosition, MaxPosition) ||
				!InRange(overlay.y, MinPosition, MaxPosition))
			throw Error(Fault::ConfigModify, "Invalid OSD source, token or position");
		if (!overlay.image.empty())
		{
			if (!assets_.contains(overlay.image) || !overlay.ports.empty())
				throw Error(Fault::ConfigModify, "Unknown local OSD asset");
		}
		else
		{
			if (!Includes(TextTypes, overlay.textType) || !Includes(DateFormats, overlay.dateFormat) ||
					!Includes(TimeFormats, overlay.timeFormat) || !InRange(overlay.fontSize, MinFontSize, MaxFontSize) ||
					!ValidColor(overlay.foreground) || !ValidColor(overlay.background) || overlay.family != FontFamily ||
					overlay.text.size() > 1024 || !ValidXmlText(overlay.text) ||
					(overlay.textType != "Plain" && (!overlay.fields.empty() || !overlay.ports.empty())))
				throw Error(Fault::ConfigModify, "Unsupported OSD text settings");
			std::set<std::string> fields;
			for (const auto& field : overlay.fields)
				if (!Includes(Fields, field) || !fields.insert(field).second)
					throw Error(Fault::ConfigModify, "Unsupported or repeated OSD text field");
			std::set<PortBinding> ports;
			for (const auto& port : overlay.ports)
				if (port.token.empty() || port.token.size() > 64 || !ValidXmlText(port.token) || !ports.insert(port).second)
					throw Error(Fault::ConfigModify, "Invalid or repeated OSD port binding");
		}
		const auto type = overlay.image.empty() ? overlay.textType : "Image";
		const int limit = overlay.image.empty() ? MaxText : ImageLimit();
		if (++counts[overlay.source][type] > limit || ++totals[overlay.source] > MaxTotal)
			throw Error(Fault::MaxOSDs, "OSD capacity reached for this video source configuration");
	}
}

void Catalog::ValidatePorts(const Overlay& overlay, const Overlay* previous) const
{
	if (overlay.ports.empty())
		return;
	const auto running = Ports();
	for (const auto& port : overlay.ports)
		if (std::ranges::find(running, port) == running.end() &&
				(!previous || std::ranges::find(previous->ports, port) == previous->ports.end()))
			throw Error(Fault::ConfigModify, "OSD port is unavailable for the selected kind");
}

void Catalog::Commit(List candidate, unsigned nextToken, const std::string& source)
{
	Validate(candidate);
	auto& revision = revisions_[source];
	auto snapshot = std::make_shared<const List>(std::move(candidate));
	std::ostringstream json;
	json << "{\"nextToken\":" << nextToken << ",\"overlays\":[";
	bool first = true;
	for (const auto& overlay : *snapshot)
	{
		if (!first)
			json << ',';
		first = false;
		boost::property_tree::write_json(json, WriteOverlay(overlay), false);
	}
	json << "]}\n";
	try
	{
		ConfigsReaderWriter(path_.string()).SaveJson(json.str());
	}
	catch (const std::exception&)
	{
		throw Error(Fault::Persistence, "Cannot persist OSD state");
	}
	nextToken_ = nextToken;
	++revision;
	current_ = std::move(snapshot);
}

std::string Catalog::Create(Overlay overlay, std::optional<std::string_view> expected)
{
	std::lock_guard lock(mutex_);
	const auto source = overlay.source;
	CheckRevision(source, expected);
	ValidatePorts(overlay);
	if (nextToken_ == std::numeric_limits<unsigned>::max())
		throw Error(Fault::ConfigModify, "OSD token range exhausted");
	overlay.token = Token(nextToken_);
	auto token = overlay.token;
	auto candidate = *current_.load();
	candidate.push_back(std::move(overlay));
	Commit(std::move(candidate), nextToken_ + 1, source);
	return token;
}

void Catalog::Set(Overlay overlay, bool preserveFamily, bool preserveFields, std::optional<std::string_view> expected,
		bool preservePorts)
{
	std::lock_guard lock(mutex_);
	const auto source = overlay.source;
	CheckRevision(source, expected);
	auto candidate = *current_.load();
	const auto entry = std::ranges::find(candidate, overlay.token, &Overlay::token);
	if (entry == candidate.end())
		throw Error(Fault::NoConfig, "Unknown OSD token");
	if (entry->source != overlay.source)
		throw Error(expected ? Fault::NoConfig : Fault::ConfigModify, "OSD belongs to a different source configuration");
	if (overlay.image.empty() && entry->image.empty())
	{
		if (preserveFamily)
			overlay.family = entry->family;
		if (preserveFields && overlay.textType == "Plain")
			overlay.fields = entry->fields;
		if (preservePorts && overlay.textType == "Plain")
			overlay.ports = entry->ports;
	}
	ValidatePorts(overlay, &*entry);
	*entry = std::move(overlay);
	Commit(std::move(candidate), nextToken_, source);
}

void Catalog::Delete(std::string_view token, std::optional<SourceRevision> expected)
{
	std::lock_guard lock(mutex_);
	if (expected)
		CheckRevision(expected->source, expected->revision);
	auto candidate = *current_.load();
	const auto entry = std::ranges::find(candidate, token, &Overlay::token);
	if (entry == candidate.end() || (expected && entry->source != expected->source))
		throw Error(Fault::NoConfig, "Unknown OSD token");
	const auto source = entry->source;
	candidate.erase(entry);
	Commit(std::move(candidate), nextToken_, source);
}
} // namespace osrv::osd
