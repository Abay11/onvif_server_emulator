#pragma once

#include <gst/gst.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

namespace osrv::rtsp
{
// The caller serializes access and waits for space independently on each track.
class ArchiveReplayOrder
{
public:
	struct TrackSelection
	{
		bool available;
		bool coverageEnd;
	};

	struct Item
	{
		std::size_t track;
		std::uint64_t stamp;
		std::unique_ptr<GstBufferList, decltype(&gst_buffer_list_unref)> packets{nullptr, gst_buffer_list_unref};
	};

	explicit ArchiveReplayOrder(const std::vector<TrackSelection>& selections);
	bool CanPublish(std::size_t track) const;
	void Push(std::size_t track, std::uint64_t stamp, GstBuffer* packet);
	void Finish(std::size_t track);
	bool Drained() const;
	std::optional<Item> Pop();

private:
	struct Track
	{
		bool finished;
		bool coverageEnd;
		std::optional<Item> tail;
		std::deque<Item> ready;
	};

	static constexpr std::size_t ReadyCapacity = 4;
	std::vector<Track> tracks_;
};
} // namespace osrv::rtsp
