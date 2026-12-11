#include "OsdRenderer.h"
#include "../onvif/PtzController.h"
#include "../utility/ChannelTopology.h"
#include "../utility/DateTime.hpp"
#include "../utility/DeviceIo.h"
#include "../utility/MediaProfilesManager.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <gst/video/video.h>
#include <pango/pangocairo.h>

namespace osrv::rtsp
{
namespace
{
using Manager = utility::media::MediaProfilesManager;

bool HasVideo(const boost::property_tree::ptree& profile)
{
	return !profile.get<std::string>("VideoSource", "").empty() && !profile.get<std::string>("VideoEncoder", "").empty();
}

OsdContext MakeContext(const Manager& manager, const boost::property_tree::ptree& profile, unsigned channel,
											 unsigned stream)
{
	const auto source = profile.get<std::string>("VideoSource", "");
	const auto ptz = profile.get<std::string>("PTZ", "");
	return {source, ptz.empty() ? "" : manager.GetConfigByToken(ptz, "PTZ").get<std::string>("NodeToken"), channel,
					stream};
}

bool IsPtz(std::string_view field)
{
	return field == "PtzOperation" || field == "PtzCoordinates";
}

std::string Operation(const ptz::Snapshot& snapshot)
{
	if (snapshot.tourState == "Touring" && snapshot.tourSpot)
		return std::format("Tour {} · Spot {} · {}", snapshot.tour, *snapshot.tourSpot + 1, snapshot.tourPhase);
	if (snapshot.recall.outcome == "Invoked")
		return "Preset " + (snapshot.recall.name.empty() ? snapshot.recall.token : snapshot.recall.name);
	if (snapshot.PanTiltMoving() || snapshot.ZoomMoving())
		return "PTZ moving";
	return {};
}

std::string PortText(const osd::PortBinding& binding, const device_io::Snapshot* state)
{
	auto label = std::string(binding.kind == osd::PortKind::DigitalInput ? "Input " : "Relay ") + binding.token;
	if (state)
	{
		if (binding.kind == osd::PortKind::DigitalInput)
		{
			const auto port = std::ranges::find(state->inputs, binding.token, &device_io::InputState::token);
			if (port != state->inputs.end())
				return label + (port->active ? ": Active" : ": Inactive");
		}
		else
		{
			const auto port = std::ranges::find(state->relays, binding.token, &device_io::RelayState::token);
			if (port != state->relays.end())
				return label + (port->closed ? ": Closed" : ": Open");
		}
	}
	return label + ": Unavailable";
}

std::string DateTime(const osd::Overlay& overlay, std::time_t now)
{
	const auto* date = "%Y-%m-%d";
	if (overlay.dateFormat == "MM/dd/yyyy")
		date = "%m/%d/%Y";
	else if (overlay.dateFormat == "dd/MM/yyyy")
		date = "%d/%m/%Y";
	const auto* time = overlay.timeFormat == "HH:mm:ss" ? "%H:%M:%S" : "%I:%M:%S %p";
	if (overlay.textType == "Date")
		return utility::datetime::FormatLocalTime(now, date);
	if (overlay.textType == "Time")
		return utility::datetime::FormatLocalTime(now, time);
	const auto format = std::format("{} {}", date, time);
	return utility::datetime::FormatLocalTime(now, format.c_str());
}

void Paint(cairo_t* cr, const osd::Color& color)
{
	cairo_set_source_rgba(cr, color.red / 255, color.green / 255, color.blue / 255,
												1.0 - static_cast<double>(color.transparency) / osd::MaxTransparency);
}

struct LayerCache
{
	std::string text;
	std::shared_ptr<cairo_surface_t> surface;
};

struct Renderer
{
	OsdPlan plan;
	std::shared_ptr<const osd::Catalog> catalog;
	std::shared_ptr<ptz::Controller> ptz;
	std::shared_ptr<LiveOsdContext> live;
	std::shared_ptr<const osd::Catalog::List> previous;
	std::shared_ptr<const OsdContext> context;
	std::vector<LayerCache> layers;
	std::map<std::string, ptz::Snapshot> positions;
	std::chrono::steady_clock::time_point sampled{};
	int width = 0, height = 0;

	void Resize(int width, int height)
	{
		this->width = width;
		this->height = height;
		layers.assign(plan.size(), {});
	}

	void Refresh()
	{
		if (!live || !catalog)
			return;
		auto next = catalog->Snapshot();
		auto profile = live->load();
		if (next == previous && profile == context)
			return;
		previous = std::move(next);
		context = std::move(profile);
		auto updated = context ? PrepareOsd(*previous, *context) : OsdPlan{};
		if (plan != updated)
		{
			plan = std::move(updated);
			layers.assign(plan.size(), {});
			sampled = {};
		}
	}

	std::string Text(const OsdLayer& layer, std::time_t now, const device_io::Snapshot* io) const
	{
		const auto& overlay = layer.overlay;
		if (overlay.textType != "Plain")
			return DateTime(overlay, now);
		if (overlay.fields.empty() && overlay.ports.empty())
			return overlay.text;
		std::string values;
		const auto snapshot = positions.find(layer.node);
		for (const auto& field : overlay.fields)
		{
			std::string value;
			if (field == "Channel")
				value = std::format("Channel {}", layer.channel);
			else if (field == "Stream")
				value = std::format("Stream {}", layer.stream);
			else if (snapshot != positions.end())
			{
				if (field == "PtzOperation")
					value = Operation(snapshot->second);
				else
				{
					const auto& [pan, tilt, zoom] = snapshot->second.position;
					value = std::format("Pan {:.2f}  Tilt {:.2f}  Zoom {:.2f}", pan, tilt, zoom);
				}
			}
			if (value.empty())
				continue;
			if (!values.empty())
				values += "  ";
			values += value;
		}
		for (const auto& port : overlay.ports)
		{
			if (!values.empty())
				values += "  ";
			values += PortText(port, io);
		}
		if (values.empty() || overlay.text.empty())
			return values;
		return overlay.text + " " + values;
	}

	std::shared_ptr<cairo_surface_t> TextSurface(cairo_t* target, const osd::Overlay& overlay, const std::string& text)
	{
		constexpr int padding = 3;
		std::unique_ptr<PangoLayout, decltype(&g_object_unref)> layout(pango_cairo_create_layout(target), g_object_unref);
		auto* font = pango_font_description_new();
		pango_font_description_set_family(font, overlay.family.c_str());
		pango_font_description_set_absolute_size(font, overlay.fontSize * PANGO_SCALE);
		pango_layout_set_font_description(layout.get(), font);
		pango_font_description_free(font);
		pango_layout_set_text(layout.get(), text.data(), text.size());
		pango_layout_set_width(layout.get(), std::max(1, width - 2 * padding) * PANGO_SCALE);
		pango_layout_set_wrap(layout.get(), PANGO_WRAP_WORD_CHAR);
		PangoRectangle ink, logical;
		pango_layout_get_pixel_extents(layout.get(), &ink, &logical);
		const int left = std::min(logical.x, ink.x), top = std::min(logical.y, ink.y);
		const int right = std::max(logical.x + logical.width, ink.x + ink.width);
		const int bottom = std::max(logical.y + logical.height, ink.y + ink.height);
		std::shared_ptr<cairo_surface_t> surface(
				cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::clamp(right - left + 2 * padding, 1, width),
																	 std::clamp(bottom - top + 2 * padding, 1, height)),
				cairo_surface_destroy);
		std::unique_ptr<cairo_t, decltype(&cairo_destroy)> cr(cairo_create(surface.get()), cairo_destroy);
		Paint(cr.get(), overlay.background);
		cairo_paint(cr.get());
		Paint(cr.get(), overlay.foreground);
		cairo_move_to(cr.get(), padding - left, padding - top);
		pango_cairo_show_layout(cr.get(), layout.get());
		return surface;
	}

	void Draw(cairo_t* cr)
	{
		Refresh();
		if (width <= 0 || height <= 0 || plan.empty())
			return;
		const auto tick = std::chrono::steady_clock::now();
		if (ptz && tick >= sampled)
		{
			sampled = tick + std::chrono::milliseconds(100);
			positions.clear();
			for (const auto& layer : plan)
				if (!layer.node.empty() && !positions.contains(layer.node))
				{
					try
					{
						positions.emplace(layer.node, ptz->Read(layer.node));
					}
					catch (const std::out_of_range&)
					{
					} // The profile can outlive a removed node.
				}
		}

		const auto now = std::time(nullptr);
		const auto io = std::ranges::any_of(plan, [](const auto& layer) { return !layer.overlay.ports.empty(); })
				? catalog->ReadIo() : nullptr;
		for (std::size_t index = 0; index < plan.size(); ++index)
		{
			const auto& overlay = plan[index].overlay;
			auto& cache = layers[index];
			if (!overlay.image.empty())
				cache.surface = catalog->Assets().at(overlay.image).surface;
			else
			{
				auto text = Text(plan[index], now, io.get());
				if (text.empty())
					continue;
				if (!cache.surface || cache.text != text)
				{
					cache.surface = TextSurface(cr, overlay, text);
					cache.text = std::move(text);
				}
			}
			auto* surface = cache.surface.get();
			const auto imageWidth = cairo_image_surface_get_width(surface);
			const auto imageHeight = cairo_image_surface_get_height(surface);
			if (!imageWidth || !imageHeight)
				continue;
			const double scale = std::min({1.0, double(width) / imageWidth, double(height) / imageHeight});
			const double freeX = width - scale * imageWidth, freeY = height - scale * imageHeight;
			const double margin = 4;
			double x = std::min(margin, freeX), y = std::min(margin, freeY);
			if (overlay.position == "Custom")
			{
				x = std::clamp((overlay.x + 1) * width / 2, 0.0, freeX);
				y = std::clamp((1 - overlay.y) * height / 2, 0.0, freeY);
			}
			else
			{
				if (overlay.position.ends_with("Right"))
					x = std::max(0.0, freeX - margin);
				if (overlay.position.starts_with("Lower"))
					y = std::max(0.0, freeY - margin);
			}
			cairo_save(cr);
			cairo_translate(cr, x, y);
			cairo_scale(cr, scale, scale);
			cairo_set_source_surface(cr, surface, 0, 0);
			cairo_paint(cr);
			cairo_restore(cr);
		}
	}
};
} // namespace

OsdContext ProfileOsdContext(const Manager& manager, const std::string& token)
{
	const auto lock = manager.Lock();
	const auto& profile = manager.GetProfileByToken(token);
	if (!HasVideo(profile) || !manager.Topology())
		return {};
	const auto owner = profile.get<std::string>("channel");
	unsigned channel = 0, stream = 0;
	for (const auto& [_, entry] : manager.Topology()->Channels())
	{
		++channel;
		if (entry.get<std::string>("token") == owner)
			break;
	}
	for (const auto& [_, entry] : manager.ReaderWriter()->ConfigsTree().get_child("MediaProfiles"))
	{
		if (!HasVideo(entry) || entry.get<std::string>("channel", "") != owner)
			continue;
		++stream;
		if (entry.get<std::string>("token") == token)
			break;
	}
	return MakeContext(manager, profile, channel, stream);
}

std::array<OsdContext, 2> AliasOsdContexts(const Manager& manager)
{
	const auto lock = manager.Lock();
	std::array<OsdContext, 2> result;
	if (!manager.Topology())
		return result;
	for (const auto& [_, channel] : manager.Topology()->Channels())
	{
		const auto owner = channel.get<std::string>("token");
		unsigned count = 0;
		for (const auto& [_, profile] : manager.ReaderWriter()->ConfigsTree().get_child("MediaProfiles"))
		{
			if (!HasVideo(profile) || profile.get<std::string>("channel", "") != owner)
				continue;
			result[count++] = ProfileOsdContext(manager, profile.get<std::string>("token"));
			if (count == result.size())
				return result;
		}
		if (count)
		{
			result[1] = result[0];
			break;
		}
	}
	return result;
}

OsdPlan PrepareOsd(const osd::Catalog::List& overlays, const OsdContext& context)
{
	OsdPlan result;
	for (const auto& overlay : overlays)
	{
		if (overlay.source != context.source)
			continue;
		OsdLayer layer{overlay};
		layer.overlay.token.clear();
		layer.overlay.source.clear();
		if (!layer.overlay.fields.empty())
		{
			if (context.node.empty())
				std::erase_if(layer.overlay.fields, IsPtz);
			if (layer.overlay.fields.empty() && layer.overlay.ports.empty())
				continue;
			if (std::ranges::any_of(layer.overlay.fields, IsPtz))
				layer.node = context.node;
			if (std::ranges::find(layer.overlay.fields, "Channel") != layer.overlay.fields.end())
				layer.channel = context.channel;
			if (std::ranges::find(layer.overlay.fields, "Stream") != layer.overlay.fields.end())
				layer.stream = context.stream;
		}
		if (layer.overlay.textType == "Plain" && layer.overlay.fields.empty() && layer.overlay.ports.empty() && layer.overlay.text.empty() &&
				layer.overlay.image.empty())
			continue;
		result.push_back(std::move(layer));
	}
	return result;
}

void AttachOsd(GstElement* pipeline, OsdPlan plan, std::shared_ptr<const osd::Catalog> catalog,
							 std::shared_ptr<ptz::Controller> ptz, std::shared_ptr<LiveOsdContext> live)
{
	auto* element = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "live_osd");
	if (!element)
		return;
	auto renderer =
			std::make_unique<Renderer>(Renderer{std::move(plan), std::move(catalog), std::move(ptz), std::move(live)});
	renderer->layers.resize(renderer->plan.size());
	g_signal_connect(element, "caps-changed", G_CALLBACK((+[](GstElement*, GstCaps* caps, gpointer data) {
										 GstVideoInfo info;
										 if (gst_video_info_from_caps(&info, caps))
											 static_cast<Renderer*>(data)->Resize(GST_VIDEO_INFO_WIDTH(&info), GST_VIDEO_INFO_HEIGHT(&info));
									 })),
									 renderer.get());
	g_signal_connect_data(
			element, "draw", G_CALLBACK((+[](GstElement*, cairo_t* cr, guint64, guint64, gpointer data) {
				try
				{
					static_cast<Renderer*>(data)->Draw(cr);
				}
				catch (const std::exception& error)
				{
					g_warning("OSD compositor: %s", error.what());
				}
			})),
			renderer.release(), +[](gpointer data, GClosure*) { delete static_cast<Renderer*>(data); }, G_CONNECT_DEFAULT);
	gst_object_unref(element);
}

void AttachOsd(GstRTSPMediaFactory* factory, std::shared_ptr<LiveOsdContext> live,
							 std::shared_ptr<const osd::Catalog> catalog, std::shared_ptr<ptz::Controller> ptz)
{
	struct Binding
	{
		std::shared_ptr<LiveOsdContext> live;
		std::shared_ptr<const osd::Catalog> catalog;
		std::shared_ptr<ptz::Controller> ptz;
	};
	g_signal_connect_data(
			factory, "media-configure", G_CALLBACK((+[](GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer data) {
				const auto& binding = *static_cast<const Binding*>(data);
				auto* element = gst_rtsp_media_get_element(media);
				AttachOsd(element, {}, binding.catalog, binding.ptz, binding.live);
				gst_object_unref(element);
			})),
			new Binding{std::move(live), std::move(catalog), std::move(ptz)},
			+[](gpointer data, GClosure*) { delete static_cast<Binding*>(data); }, G_CONNECT_DEFAULT);
}
} // namespace osrv::rtsp
