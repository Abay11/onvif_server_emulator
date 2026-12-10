#pragma once

#include "../utility/OsdCatalog.h"
#include <array>
#include <atomic>
#include <gst/rtsp-server/rtsp-server.h>

namespace utility::media
{
class MediaProfilesManager;
}

namespace osrv
{
namespace ptz
{
class Controller;
}
namespace rtsp
{
struct OsdContext
{
	std::string source, node;
	unsigned channel = 0, stream = 0;
	auto operator<=>(const OsdContext&) const = default;
};

using LiveOsdContext = std::atomic<std::shared_ptr<const OsdContext>>;

OsdContext ProfileOsdContext(const utility::media::MediaProfilesManager& manager, const std::string& profile);
std::array<OsdContext, 2> AliasOsdContexts(const utility::media::MediaProfilesManager& manager);

struct OsdLayer
{
	osd::Overlay overlay;
	std::string node;
	unsigned channel = 0, stream = 0;
	auto operator<=>(const OsdLayer&) const = default;
};

using OsdPlan = std::vector<OsdLayer>;
inline constexpr auto OsdPipeline =
		" ! videoconvert ! cairooverlay name=live_osd ! videoconvert ! video/x-raw,format=I420";

OsdPlan PrepareOsd(const osd::Catalog::List& overlays, const OsdContext& context);
void AttachOsd(GstElement* pipeline, OsdPlan plan, std::shared_ptr<const osd::Catalog> catalog,
							 std::shared_ptr<ptz::Controller> ptz, std::shared_ptr<LiveOsdContext> live = {});
void AttachOsd(GstRTSPMediaFactory* factory, std::shared_ptr<LiveOsdContext> live,
							 std::shared_ptr<const osd::Catalog> catalog, std::shared_ptr<ptz::Controller> ptz);
} // namespace rtsp
} // namespace osrv
