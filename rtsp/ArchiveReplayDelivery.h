#pragma once

#include "ArchiveReplayOrder.h"

#include <gst/rtsp-server/rtsp-server.h>

namespace osrv::rtsp
{
class ArchiveReplayDelivery
{
public:
	struct RtpInfo
	{
		guint16 sequence;
		guint32 timestamp;
	};

	ArchiveReplayDelivery();
	~ArchiveReplayDelivery();
	ArchiveReplayDelivery(const ArchiveReplayDelivery&) = delete;
	ArchiveReplayDelivery& operator=(const ArchiveReplayDelivery&) = delete;

	void WatchTransport(GstRTSPStreamTransport* transport);
	bool Prepare(GstRTSPContext* context, const std::vector<ArchiveReplayOrder::TrackSelection>& selections, guint cseq);
	void Start();
	void Cancel(bool armedOnly = false);
	void PassThrough();
	bool Coordinating() const;
	std::optional<RtpInfo> FirstPacket(std::size_t track) const;
	void WatchRtpBin(GstElement* rtpbin);

private:
	struct State;
	std::shared_ptr<State> state_;
};
} // namespace osrv::rtsp
