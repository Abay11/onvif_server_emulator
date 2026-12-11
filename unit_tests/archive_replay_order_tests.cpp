#include "../rtsp/ArchiveReplayOrder.h"
#include <boost/test/unit_test.hpp>
#include <gst/rtp/gstrtpbuffer.h>

namespace
{
using osrv::rtsp::ArchiveReplayOrder;

void Publish(ArchiveReplayOrder& order, std::size_t track, std::uint64_t stamp, guint16 sequence)
{
	g_autoptr(GstBuffer) buffer = gst_rtp_buffer_new_allocate(1, 0, 0);
	GstRTPBuffer packet = GST_RTP_BUFFER_INIT;
	BOOST_REQUIRE(gst_rtp_buffer_map(buffer, GST_MAP_WRITE, &packet));
	gst_rtp_buffer_set_seq(&packet, sequence);
	BOOST_REQUIRE(gst_rtp_buffer_set_extension_data(&packet, 0xABAC, 3));
	gst_rtp_buffer_unmap(&packet);
	BOOST_REQUIRE(order.CanPublish(track));
	order.Push(track, stamp, buffer);
}

void CheckNext(ArchiveReplayOrder& order, std::size_t track, std::uint64_t stamp,
		std::initializer_list<guint16> sequences, guint8 flags = 0)
{
	auto item = order.Pop();
	BOOST_REQUIRE(item);
	BOOST_CHECK_EQUAL(item->track, track);
	BOOST_CHECK_EQUAL(item->stamp, stamp);
	BOOST_REQUIRE_EQUAL(gst_buffer_list_length(item->packets.get()), sequences.size());
	guint index = 0;
	for (auto sequence : sequences)
	{
		GstRTPBuffer packet = GST_RTP_BUFFER_INIT;
		BOOST_REQUIRE(gst_rtp_buffer_map(gst_buffer_list_get(item->packets.get(), index), GST_MAP_READ, &packet));
		BOOST_CHECK_EQUAL(gst_rtp_buffer_get_seq(&packet), sequence);
		gpointer extension;
		BOOST_REQUIRE(gst_rtp_buffer_get_extension_data(&packet, nullptr, &extension, nullptr));
		BOOST_CHECK_EQUAL(static_cast<guint8*>(extension)[8], index == 0 ? flags : 0);
		gst_rtp_buffer_unmap(&packet);
		++index;
	}
}
} // namespace

BOOST_AUTO_TEST_SUITE(archive_replay_order)

BOOST_AUTO_TEST_CASE(merges_independent_producers_and_preserves_jpeg_fragments)
{
	gst_init(nullptr, nullptr);
	ArchiveReplayOrder order({{true, true}, {true, false}, {true, true}});
	for (guint16 index = 0; index < 5; ++index)
		Publish(order, 1, index * 2, index);
	BOOST_CHECK(!order.CanPublish(1));
	BOOST_CHECK(!order.Pop());

	Publish(order, 0, 0, 65535);
	Publish(order, 0, 0, 0);
	Publish(order, 0, 4, 1);
	Publish(order, 0, 4, 2);
	Publish(order, 2, 0, 0);
	BOOST_CHECK(!order.Pop());
	Publish(order, 2, 8, 1);

	CheckNext(order, 0, 0, {65535, 0});
	order.Finish(0);
	CheckNext(order, 1, 0, {0});
	BOOST_CHECK(order.CanPublish(1));
	CheckNext(order, 2, 0, {0});
	// Sparse metadata has a later head, so audio can continue from this point.
	order.Finish(2);
	order.Finish(1);
	CheckNext(order, 1, 2, {1});
	CheckNext(order, 0, 4, {1, 2}, 0x50);
	CheckNext(order, 1, 4, {2});
	CheckNext(order, 1, 6, {3});
	CheckNext(order, 1, 8, {4}, 0x10);
	CheckNext(order, 2, 8, {1}, 0x50);
	BOOST_CHECK(order.Drained());
	BOOST_CHECK(!order.Pop());
}

BOOST_AUTO_TEST_CASE(only_waits_for_selected_tracks)
{
	gst_init(nullptr, nullptr);
	ArchiveReplayOrder order({{true, false}, {false, false}, {false, false}});
	BOOST_CHECK(!order.CanPublish(1));
	BOOST_CHECK(!order.CanPublish(2));
	Publish(order, 0, 0, 0);
	Publish(order, 0, 1, 1);
	CheckNext(order, 0, 0, {0});
	order.Finish(0);
	CheckNext(order, 0, 1, {1}, 0x10);
	BOOST_CHECK(order.Drained());
}

BOOST_AUTO_TEST_SUITE_END()
