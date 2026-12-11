#include "ArchiveReplayDelivery.h"

#include <gst/rtp/gstrtcpbuffer.h>
#include <gst/rtp/gstrtpbuffer.h>

#include <charconv>
#include <condition_variable>
#include <mutex>
#include <string_view>
#include <thread>

namespace osrv::rtsp
{
namespace
{
struct Wake
{
	std::mutex mutex;
	std::condition_variable changed;
};

struct Receipt
{
	std::shared_ptr<Wake> wake;
	std::uint64_t count = 0;
};

using SharedReceipt = std::shared_ptr<Receipt>;
constexpr auto ReceiptKey = "archive-send-receipt";

using Buffer = std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)>;
using Object = std::unique_ptr<GObject, decltype(&g_object_unref)>;
using Transport = std::unique_ptr<GstRTSPStreamTransport, decltype(&g_object_unref)>;

struct Datagram
{
	Object socket{nullptr, g_object_unref};
	Object address{nullptr, g_object_unref};

	bool Send(GstBuffer* packet) const
	{
		GstMapInfo map;
		if (!gst_buffer_map(packet, &map, GST_MAP_READ))
			return false;
		GOutputVector bytes{map.data, map.size};
		gsize sent = 0;
		const auto result = g_socket_send_message_with_timeout(G_SOCKET(socket.get()), G_SOCKET_ADDRESS(address.get()),
				&bytes, 1, nullptr, 0, 0, 100000, &sent, nullptr, nullptr);
		gst_buffer_unmap(packet, &map);
		return result == G_POLLABLE_RETURN_OK;
	}
};

struct TrackTransport
{
	Transport tcp{nullptr, g_object_unref};
	std::shared_ptr<Receipt> receipt;
	Datagram rtp, rtcp;

	bool Configure(GstRTSPStreamTransport* transport)
	{
		const auto* parameters = gst_rtsp_stream_transport_get_transport(transport);
		if (parameters->lower_transport == GST_RTSP_LOWER_TRANS_TCP)
		{
			tcp.reset(GST_RTSP_STREAM_TRANSPORT(g_object_ref(transport)));
			const auto* observer = static_cast<SharedReceipt*>(g_object_get_data(G_OBJECT(transport), ReceiptKey));
			if (observer)
				receipt = *observer;
			return receipt != nullptr;
		}

		auto* stream = gst_rtsp_stream_transport_get_stream(transport);
		g_autoptr(GInetAddress) address = g_inet_address_new_from_string(parameters->destination);
		if (!address)
			return false;
		const auto family = g_inet_address_get_family(address);
		const bool multicast = parameters->lower_transport == GST_RTSP_LOWER_TRANS_UDP_MCAST;
		const auto ports = multicast ? parameters->port : parameters->client_port;
		rtp.socket.reset(G_OBJECT(multicast ? gst_rtsp_stream_get_rtp_multicast_socket(stream, family) :
											 gst_rtsp_stream_get_rtp_socket(stream, family)));
		rtcp.socket.reset(G_OBJECT(multicast ? gst_rtsp_stream_get_rtcp_multicast_socket(stream, family) :
											  gst_rtsp_stream_get_rtcp_socket(stream, family)));
		rtp.address.reset(G_OBJECT(g_inet_socket_address_new(address, ports.min)));
		rtcp.address.reset(G_OBJECT(g_inet_socket_address_new(address, ports.max)));
		return rtp.socket && rtcp.socket;
	}

	bool Send(GstBufferList* packets, bool control) const
	{
		if (tcp)
			return control ? gst_rtsp_stream_transport_send_rtcp_list(tcp.get(), packets) :
							 gst_rtsp_stream_transport_send_rtp_list(tcp.get(), packets);
		for (guint index = 0; index < gst_buffer_list_length(packets); ++index)
			if (!(control ? rtcp : rtp).Send(gst_buffer_list_get(packets, index)))
				return false;
		return true;
	}
};

bool ContainsBye(GstBuffer* buffer)
{
	GstRTCPBuffer rtcp = GST_RTCP_BUFFER_INIT;
	if (!gst_rtcp_buffer_map(buffer, GST_MAP_READ, &rtcp))
		return false;
	GstRTCPPacket packet;
	bool bye = false;
	for (auto valid = gst_rtcp_buffer_get_first_packet(&rtcp, &packet); valid; valid = gst_rtcp_packet_move_to_next(&packet))
		if (gst_rtcp_packet_get_type(&packet) == GST_RTCP_TYPE_BYE)
		{
			bye = true;
			break;
		}
	gst_rtcp_buffer_unmap(&rtcp);
	return bye;
}
} // namespace

struct ArchiveReplayDelivery::State
{
	enum class Mode { Native, Stopped, Armed, Playing };
	struct Track
	{
		bool negotiated = false;
		bool available = false;
		bool segment = false;
		bool ended = false;
		bool prerolled = false;
		std::optional<RtpInfo> first;
		TrackTransport transport;
		Buffer report{nullptr, gst_buffer_unref};
		Buffer bye{nullptr, gst_buffer_unref};
	};
	struct Output
	{
		ArchiveReplayOrder::Item item;
		bool control = false;
	};

	const std::shared_ptr<Wake> wake = std::make_shared<Wake>();
	std::mutex submission;
	std::thread worker;
	std::uint64_t generation = 0;
	guint cseq = 0;
	Mode mode = Mode::Native;
	bool stopping = false;
	std::optional<ArchiveReplayOrder> order;
	std::vector<Track> tracks;
	// A batch already queued on the connection stays ahead of a replacement
	// PLAY response. Keep its receipt until the writer has finished with it.
	std::shared_ptr<Receipt> inFlight;
	std::uint64_t receiptCount = 0;

	void Reset(Mode next)
	{
		++generation;
		mode = next;
		order.reset();
		tracks.clear();
		wake->changed.notify_all();
	}

	std::optional<Output> Next()
	{
		// Reports can go between access units. Leave normal BYE pending until
		// all media has crossed the transport and any interleaved write completed.
		const bool drained = order->Drained();
		for (std::size_t index = 0; index < tracks.size(); ++index)
		{
			auto& track = tracks[index];
			auto& packet = drained && track.bye ? track.bye : track.report;
			if (packet)
			{
				ArchiveReplayOrder::Item item{index, 0};
				item.packets.reset(gst_buffer_list_new_sized(1));
				gst_buffer_list_add(item.packets.get(), packet.release());
				return Output{std::move(item), true};
			}
		}
		if (auto item = order->Pop())
		{
			wake->changed.notify_all();
			return Output{std::move(*item)};
		}
		return std::nullopt;
	}

	void Dispatch()
	{
		std::unique_lock lock(wake->mutex);
		while (!stopping)
		{
			if (inFlight && inFlight->count != receiptCount)
				inFlight.reset();
			auto output = mode == Mode::Playing && !inFlight ? Next() : std::nullopt;
			if (!output)
			{
				wake->changed.wait(lock);
				continue;
			}
			const auto current = generation;
			lock.unlock();
			std::unique_lock sending(submission);
			lock.lock();
			if (generation != current)
				continue;
			const auto& destination = tracks[output->item.track].transport;
			inFlight = destination.receipt;
			if (inFlight)
				receiptCount = inFlight->count;
			lock.unlock();
			const bool sent = destination.Send(output->item.packets.get(), output->control);
			lock.lock();
			if (!sent)
			{
				inFlight.reset();
				Reset(Mode::Stopped);
			}
		}
	}

	void Publish(GstPad* pad, std::unique_lock<std::mutex>& lock, std::size_t track, GstBuffer* buffer)
	{
		GstRTPBuffer packet = GST_RTP_BUFFER_INIT;
		if (!gst_rtp_buffer_map(buffer, GST_MAP_READ, &packet))
			return;
		guint16 profile;
		guint words;
		gpointer extension = nullptr;
		const bool stamped = gst_rtp_buffer_get_extension_data(&packet, &profile, &extension, &words) &&
			profile == 0xABAC && words >= 3;
		const auto* bytes = static_cast<const guint8*>(extension);
		const auto matches = stamped && bytes[9] == cseq;
		const auto stamp = matches ? GST_READ_UINT64_BE(bytes) : 0;
		const RtpInfo first{gst_rtp_buffer_get_seq(&packet), gst_rtp_buffer_get_timestamp(&packet)};
		gst_rtp_buffer_unmap(&packet);
		if (!matches)
			return;

		const auto current = generation;
		if (!tracks[track].first)
			tracks[track].first = first;
		Preroll(pad, lock, tracks[track]);
		wake->changed.wait(lock, [&] { return generation != current || order->CanPublish(track); });
		if (generation == current)
		{
			order->Push(track, stamp, buffer);
			wake->changed.notify_all();
		}
	}

	static void Preroll(GstPad* pad, std::unique_lock<std::mutex>& lock, Track& track)
	{
		if (track.prerolled)
			return;
		track.prerolled = true;
		// Complete the native sink's pending preroll without queuing RTP
		// on its independent transport path.
		lock.unlock();
		g_autoptr(GstPad) sink = gst_pad_get_peer(pad);
		if (sink)
			gst_pad_send_event(sink, gst_event_new_gap(0, 0));
		lock.lock();
	}

	GstPadProbeReturn Handle(GstPad* pad, std::size_t index, bool control, GstPadProbeInfo* info)
	{
		std::unique_lock lock(wake->mutex);
		if (mode == Mode::Native)
			return GST_PAD_PROBE_OK;
		if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
		{
			const auto type = GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info));
			if (!control && index < tracks.size() && tracks[index].negotiated)
			{
				if (type == GST_EVENT_SEGMENT)
					tracks[index].segment = true;
				else if (type == GST_EVENT_EOS && tracks[index].available && tracks[index].segment)
				{
					tracks[index].ended = true;
					order->Finish(index);
					wake->changed.notify_all();
				}
			}
			return type == GST_EVENT_EOS ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
		}

		if (index >= tracks.size() || !tracks[index].negotiated)
			return GST_PAD_PROBE_DROP;
		if (!tracks[index].available)
		{
			if (!control && tracks[index].segment)
				Preroll(pad, lock, tracks[index]);
			return GST_PAD_PROBE_DROP;
		}
		const auto current = generation;
		const auto buffer = [&](GstBuffer* packet) {
			if (control)
			{
				auto& track = tracks[index];
				const bool bye = ContainsBye(packet);
				if (bye && !track.ended)
					return;
				auto& target = bye ? track.bye : track.report;
				target.reset(gst_buffer_ref(packet));
				wake->changed.notify_all();
			}
			else if (tracks[index].segment)
				Publish(pad, lock, index, packet);
		};
		if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
		{
			auto* list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
			for (guint entry = 0; entry < gst_buffer_list_length(list) && generation == current; ++entry)
				buffer(gst_buffer_list_get(list, entry));
		}
		else
			buffer(GST_PAD_PROBE_INFO_BUFFER(info));
		return GST_PAD_PROBE_DROP;
	}
};

ArchiveReplayDelivery::ArchiveReplayDelivery() : state_(std::make_shared<State>())
{
}

ArchiveReplayDelivery::~ArchiveReplayDelivery()
{
	{
		std::scoped_lock submission(state_->submission);
		std::scoped_lock lock(state_->wake->mutex);
		state_->stopping = true;
		state_->Reset(State::Mode::Stopped);
	}
	if (state_->worker.joinable())
		state_->worker.join();
}

void ArchiveReplayDelivery::WatchTransport(GstRTSPStreamTransport* transport)
{
	if (gst_rtsp_stream_transport_get_transport(transport)->lower_transport != GST_RTSP_LOWER_TRANS_TCP ||
			g_object_get_data(G_OBJECT(transport), ReceiptKey))
		return;
	auto* observer = new SharedReceipt(std::make_shared<Receipt>(Receipt{state_->wake}));
	g_object_set_data(G_OBJECT(transport), ReceiptKey, observer);
	gst_rtsp_stream_transport_set_message_sent(transport,
			+[](gpointer data) {
				auto& receipt = **static_cast<SharedReceipt*>(data);
				std::scoped_lock lock(receipt.wake->mutex);
				++receipt.count;
				receipt.wake->changed.notify_all();
			}, observer, +[](gpointer data) { delete static_cast<SharedReceipt*>(data); });
}

bool ArchiveReplayDelivery::Prepare(GstRTSPContext* context,
		const std::vector<ArchiveReplayOrder::TrackSelection>& selections, guint cseq)
{
	std::vector<State::Track> tracks(selections.size());
	for (std::size_t index = 0; index < selections.size(); ++index)
	{
		auto* transport = gst_rtsp_session_media_get_transport(context->sessmedia, index);
		tracks[index].negotiated = transport != nullptr;
		tracks[index].available = selections[index].available;
		if (tracks[index].available && (!transport || !tracks[index].transport.Configure(transport)))
			return false;
	}
	std::scoped_lock submission(state_->submission);
	std::scoped_lock lock(state_->wake->mutex);
	state_->Reset(State::Mode::Armed);
	state_->tracks = std::move(tracks);
	state_->order.emplace(selections);
	state_->cseq = cseq;
	if (!state_->worker.joinable())
		state_->worker = std::thread([state = state_.get()] { state->Dispatch(); });
	return true;
}

void ArchiveReplayDelivery::Start()
{
	std::scoped_lock lock(state_->wake->mutex);
	if (state_->mode == State::Mode::Armed)
	{
		state_->mode = State::Mode::Playing;
		state_->wake->changed.notify_all();
	}
}

void ArchiveReplayDelivery::Cancel(bool armedOnly)
{
	std::scoped_lock submission(state_->submission);
	std::scoped_lock lock(state_->wake->mutex);
	if (armedOnly ? state_->mode == State::Mode::Armed : state_->mode != State::Mode::Native)
		state_->Reset(State::Mode::Stopped);
}

void ArchiveReplayDelivery::PassThrough()
{
	std::scoped_lock submission(state_->submission);
	std::scoped_lock lock(state_->wake->mutex);
	state_->Reset(State::Mode::Native);
}

bool ArchiveReplayDelivery::Coordinating() const
{
	std::scoped_lock lock(state_->wake->mutex);
	return state_->mode != State::Mode::Native;
}

std::optional<ArchiveReplayDelivery::RtpInfo> ArchiveReplayDelivery::FirstPacket(std::size_t track) const
{
	std::scoped_lock lock(state_->wake->mutex);
	return track < state_->tracks.size() ? state_->tracks[track].first : std::nullopt;
}

void ArchiveReplayDelivery::WatchRtpBin(GstElement* rtpbin)
{
	struct Probe
	{
		std::weak_ptr<State> state;
		std::size_t index;
		bool control;
	};
	using WeakState = std::weak_ptr<State>;
	g_signal_connect_data(rtpbin, "pad-added", G_CALLBACK((+[](GstElement*, GstPad* pad, gpointer data) {
		std::string_view name = GST_PAD_NAME(pad);
		const bool control = name.starts_with("send_rtcp_src_");
		if (!control && !name.starts_with("send_rtp_src_"))
			return;
		name.remove_prefix(control ? sizeof("send_rtcp_src_") - 1 : sizeof("send_rtp_src_") - 1);
		std::size_t index;
		const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), index);
		if (error != std::errc{} || end != name.data() + name.size())
			return;
		gst_pad_add_probe(pad, static_cast<GstPadProbeType>(
				GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
				+[](GstPad* pad, GstPadProbeInfo* info, gpointer data) {
					const auto& probe = *static_cast<const Probe*>(data);
					if (auto state = probe.state.lock())
						return state->Handle(pad, probe.index, probe.control, info);
					return GST_PAD_PROBE_OK;
				}, new Probe{*static_cast<WeakState*>(data), index, control},
				+[](gpointer data) { delete static_cast<Probe*>(data); });
	})), new WeakState(state_), +[](gpointer data, GClosure*) { delete static_cast<WeakState*>(data); }, G_CONNECT_DEFAULT);
}
} // namespace osrv::rtsp
