#pragma once

#include "OsdRenderer.h"

class ILogger;

namespace osrv::rtsp
{
class VideoProducerPool
{
public:
	VideoProducerPool(ILogger& logger, GMainContext* context, std::shared_ptr<const osd::Catalog> catalog,
										std::shared_ptr<ptz::Controller> ptz);
	~VideoProducerPool();
	void Attach(GstRTSPMediaFactory* factory, std::string launch, std::shared_ptr<LiveOsdContext> context);
	void Stop();

private:
	struct State;
	std::shared_ptr<State> state_;
	GSource* refresh_;
};
} // namespace osrv::rtsp
