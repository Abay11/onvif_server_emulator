#pragma once

#include <atomic>
#include <cairo.h>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace osrv::device_io { class Controller; struct Snapshot; }

namespace osrv::osd
{
inline constexpr int MaxTotal = 8, MaxText = 6, MaxImage = 2;
inline constexpr int MinFontSize = 8, MaxFontSize = 96, MaxTransparency = 255;
inline constexpr int MinRgb = 0, MaxRgb = 255, MinPosition = -1, MaxPosition = 1;
inline constexpr std::string_view FontFamily = "DejaVu Sans";
inline constexpr std::string_view ColorSpace = "http://www.onvif.org/ver10/colorspace/RGB";
inline constexpr std::string_view Extension = "urn:osrv:osd:1";
inline constexpr std::string_view Positions[] = {"UpperLeft", "UpperRight", "LowerLeft", "LowerRight", "Custom"};
inline constexpr std::string_view TextTypes[] = {"Plain", "Date", "Time", "DateAndTime"};
inline constexpr std::string_view DateFormats[] = {"yyyy-MM-dd", "MM/dd/yyyy", "dd/MM/yyyy"};
inline constexpr std::string_view TimeFormats[] = {"HH:mm:ss", "hh:mm:ss tt"};
inline constexpr std::string_view Fields[] = {"PtzCoordinates", "PtzOperation", "Channel", "Stream"};
inline constexpr std::string_view ImagePath = "/onvif/osd-images/";

struct Color
{
	double red = 255, green = 255, blue = 255;
	int transparency = 0;
	auto operator<=>(const Color&) const = default;
};

enum class PortKind { DigitalInput, RelayOutput };

std::string_view PortKindName(PortKind kind);
PortKind ParsePortKind(std::string_view name);

struct PortBinding
{
	PortKind kind;
	std::string token;
	auto operator<=>(const PortBinding&) const = default;
};

struct Overlay
{
	std::string token;
	std::string source;
	std::string position = "UpperLeft";
	double x = 0, y = 0;
	std::string image;
	std::string textType = "Plain";
	std::string text;
	std::string dateFormat = "yyyy-MM-dd", timeFormat = "HH:mm:ss";
	int fontSize = 24;
	Color foreground;
	Color background{0, 0, 0, 96};
	std::string family{FontFamily};
	std::vector<std::string> fields;
	std::vector<PortBinding> ports;
	auto operator<=>(const Overlay&) const = default;
};

struct Asset
{
	std::string png;
	std::shared_ptr<cairo_surface_t> surface;
};

enum class Fault
{
	NoConfig,
	MaxOSDs,
	ConfigModify,
	Conflict,
	Persistence
};
class Error : public std::runtime_error
{
public:
	Error(Fault fault, const char* message) : std::runtime_error(message), fault(fault)
	{
	}
	Fault fault;
};

class Catalog
{
public:
	using List = std::vector<Overlay>;
	struct SourceState
	{
		List overlays;
		std::string revision;
	};
	struct SourceRevision
	{
		std::string_view source;
		std::string_view revision;
	};

	Catalog(const std::filesystem::path& directory, const std::string& advertisedBase,
			std::shared_ptr<device_io::Controller> io = {});
	std::shared_ptr<const device_io::Snapshot> ReadIo() const;
	std::vector<PortBinding> Ports() const;

	std::shared_ptr<const List> Snapshot() const;
	SourceState ReadSource(std::string_view source) const;
	const std::map<std::string, Asset>& Assets() const
	{
		return assets_;
	}
	int ImageLimit() const { return assets_.empty() ? 0 : MaxImage; }
	std::string ImageUri(std::string_view id) const;
	std::string ImageId(std::string_view uri) const;
	std::string Create(Overlay overlay, std::optional<std::string_view> expected = {});
	void Set(Overlay overlay, bool preserveFamily, bool preserveFields, std::optional<std::string_view> expected = {},
			bool preservePorts = false);
	void Delete(std::string_view token, std::optional<SourceRevision> expected = {});

private:
	void Validate(const List& candidate) const;
	void ValidatePorts(const Overlay& overlay, const Overlay* previous = nullptr) const;
	std::string Revision(std::string_view source) const;
	void CheckRevision(std::string_view source, std::optional<std::string_view> expected) const;
	void Commit(List candidate, unsigned nextToken, const std::string& source);

	std::filesystem::path path_;
	std::string advertisedBase_;
	const std::shared_ptr<device_io::Controller> io_;
	std::map<std::string, Asset> assets_;
	mutable std::mutex mutex_;
	std::atomic<std::shared_ptr<const List>> current_;
	const std::string revisionPrefix_;
	std::map<std::string, std::uint64_t, std::less<>> revisions_;
	unsigned nextToken_ = 1;
};
} // namespace osrv::osd
