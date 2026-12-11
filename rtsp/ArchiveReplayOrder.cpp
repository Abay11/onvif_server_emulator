#include "ArchiveReplayOrder.h"

#include <algorithm>
#include <gst/rtp/gstrtpbuffer.h>

namespace osrv::rtsp
{
ArchiveReplayOrder::ArchiveReplayOrder(const std::vector<TrackSelection>& selections)
{
	tracks_.reserve(selections.size());
	for (const auto& selection : selections)
		tracks_.push_back(Track{!selection.available, selection.coverageEnd, {}, {}});
}

bool ArchiveReplayOrder::CanPublish(std::size_t track) const
{
	return !tracks_[track].finished && tracks_[track].ready.size() < ReadyCapacity;
}

void ArchiveReplayOrder::Push(std::size_t track, std::uint64_t stamp, GstBuffer* packet)
{
	auto& queue = tracks_[track];
	if (!queue.tail || queue.tail->stamp != stamp)
	{
		if (queue.tail)
			queue.ready.push_back(std::move(*queue.tail));
		queue.tail.emplace(Item{track, stamp});
		queue.tail->packets.reset(gst_buffer_list_new());
	}
	gst_buffer_list_add(queue.tail->packets.get(), gst_buffer_ref(packet));
}

void ArchiveReplayOrder::Finish(std::size_t track)
{
	auto& queue = tracks_[track];
	queue.finished = true;
	if (!queue.tail)
		return;

	// ONVIF puts terminal flags on the first packet of the final access unit.
	auto* first = gst_buffer_list_get_writable(queue.tail->packets.get(), 0);
	GstRTPBuffer packet = GST_RTP_BUFFER_INIT;
	if (gst_rtp_buffer_map(first, GST_MAP_READWRITE, &packet))
	{
		guint16 profile;
		guint words;
		gpointer extension;
		if (gst_rtp_buffer_get_extension_data(&packet, &profile, &extension, &words) && profile == 0xABAC && words >= 3)
			static_cast<guint8*>(extension)[8] |= queue.coverageEnd ? 0x50 : 0x10;
		gst_rtp_buffer_unmap(&packet);
	}
	queue.ready.push_back(std::move(*queue.tail));
	queue.tail.reset();
}

bool ArchiveReplayOrder::Drained() const
{
	return std::ranges::all_of(tracks_, [](const auto& track) { return track.finished && track.ready.empty(); });
}

std::optional<ArchiveReplayOrder::Item> ArchiveReplayOrder::Pop()
{
	Track* earliest = nullptr;
	for (auto& track : tracks_)
	{
		if (track.ready.empty())
		{
			if (!track.finished)
				return std::nullopt;
			continue;
		}
		if (!earliest || track.ready.front().stamp < earliest->ready.front().stamp)
			earliest = &track;
	}
	if (!earliest)
		return std::nullopt;

	auto item = std::move(earliest->ready.front());
	earliest->ready.pop_front();
	return item;
}
} // namespace osrv::rtsp
