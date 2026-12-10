#include "PtzEvents.h"

#include "../onvif/PtzController.h"
#include "EventSource.h"
#include "ptz_service.h"

#include <format>

namespace osrv::ptz
{
namespace
{
constexpr auto MovementTopic = "osrv:PTZ/Movement";
constexpr auto AuxiliaryTopic = "osrv:PTZ/Auxiliary";
constexpr auto TourTopic = "tns1:PTZController/PTZPresetTours/Configuration";
constexpr auto PresetRoot = "tns1:PTZController/PTZPresets/";

std::string Utc()
{
	return std::format("{:%FT%T}Z", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
}
} // namespace

void Controller::Observe(EventSink sink)
{
	std::lock_guard lock(mutex_);
	eventSink_ = std::move(sink);
}

void Controller::Emit(event::NotificationMessage message)
{
	if (!eventSink_)
		return;
	message.utc_time = Utc();
	eventSink_(std::move(message));
}

event::NotificationMessage Controller::MovementMessage(const Node& node, const char* operation) const
{
	event::NotificationMessage event;
	event.topic = MovementTopic;
	event.property_operation = operation;
	event.video_source = node.source;
	event.source_item_descriptions = {{"NodeToken", node.token}};
	event.data_simple_items = {
			{"Pan", std::format("{}", node.position[0])},
			{"Tilt", std::format("{}", node.position[1])},
			{"Zoom", std::format("{}", node.position[2])},
			{"PanTiltMoveStatus", node.axes[0].velocity != 0 || node.axes[1].velocity != 0 ? "MOVING" : "IDLE"},
			{"ZoomMoveStatus", node.axes[2].velocity != 0 ? "MOVING" : "IDLE"}};
	return event;
}

void Controller::ReportMovement(Node& node)
{
	const std::array moving{node.axes[0].velocity != 0, node.axes[1].velocity != 0, node.axes[2].velocity != 0};
	if (node.reportedMoving != moving)
	{
		node.reportedMoving = moving;
		Emit(MovementMessage(node, "Changed"));
	}
}

void Controller::PresetEvent(const RecallContext& recall, const char* verb)
{
	event::NotificationMessage event;
	event.topic = std::string(PresetRoot) + verb;
	event.video_source = recall.route.source;
	event.source_item_descriptions = {{"PTZConfigurationToken", recall.route.configuration}};
	event.data_simple_items = {{"PresetToken", recall.token}, {"PresetName", recall.name}};
	Emit(std::move(event));
}

void Controller::ReportRecall(Node& node)
{
	if (node.reached && node.position != node.reached->target)
	{
		PresetEvent(*node.reached, "Left");
		node.reached.reset();
	}
	if (!node.recalling || Moving(node))
		return;
	if (node.position == node.recalling->target)
	{
		node.recall.outcome = "Reached";
		PresetEvent(*node.recalling, "Reached");
		node.reached = std::move(node.recalling);
	}
	else
	{
		CancelRecall(node);
		return;
	}
	node.recalling.reset();
}

void Controller::CancelRecall(Node& node)
{
	if (!node.recalling)
		return;
	node.recall.outcome = "Aborted";
	PresetEvent(*node.recalling, "Aborted");
	node.recalling.reset();
}

event::NotificationMessage Controller::TourMessage(const Node& node, const Tour& tour, const char* operation,
																									 bool stateChange) const
{
	event::NotificationMessage event;
	event.topic = TourTopic;
	event.property_operation = operation;
	if (const auto route = routes_.find(tour.profile); route != routes_.end())
		event.video_source = route->second.source;
	event.source_item_descriptions = {{"ProfileToken", tour.profile}, {"PresetTourToken", tour.token}};
	event.data_simple_items = {{"StateChange", stateChange ? "true" : "false"}};
	Tree item;
	item.put("<xmlattr>.Name", "PresetTour");
	auto payload = WriteTour(Status(node, tour));
	payload.put("<xmlattr>.xmlns:xsi", "http://www.w3.org/2001/XMLSchema-instance");
	payload.put("<xmlattr>.xsi:type", "tt:PresetTour");
	item.put_child("tt:PresetTour", payload);
	event.data_element_items.push_back(std::move(item));
	return event;
}

void Controller::TourEvent(const Node& node, const Tour& tour, const char* operation, bool stateChange)
{
	Emit(TourMessage(node, tour, operation, stateChange));
}

std::vector<event::NotificationMessage> Controller::Properties()
{
	std::lock_guard lock(mutex_);
	std::vector<event::NotificationMessage> result;
	const auto utc = Utc();
	for (const auto& [_, node] : nodes_)
	{
		auto& movement = result.emplace_back(MovementMessage(node, "Initialized"));
		movement.utc_time = utc;
		for (const auto& [unused, tour] : node.tours)
		{
			auto& configuration = result.emplace_back(TourMessage(node, tour, "Initialized", false));
			configuration.utc_time = utc;
		}
	}
	return result;
}
} // namespace osrv::ptz

namespace osrv::event
{
std::vector<EventTopicDescription> PtzEventTopics()
{
	using namespace ptz;
	using Fields = std::vector<std::pair<std::string, std::string>>;
	const Fields node{{"NodeToken", "tt:ReferenceToken"}};
	std::vector<EventTopicDescription> result{
			{MovementTopic,
			 node,
			 {{"Pan", "xsd:float"},
				{"Tilt", "xsd:float"},
				{"Zoom", "xsd:float"},
				{"PanTiltMoveStatus", "tt:MoveStatus"},
				{"ZoomMoveStatus", "tt:MoveStatus"}},
			 true,
			 {}},
			{AuxiliaryTopic,
			 node,
			 {{"Accessory", "xsd:string"}, {"Command", "xsd:string"}, {"Mode", "xsd:string"}},
			 false,
			 {}},
			{TourTopic,
			 {{"ProfileToken", "tt:ReferenceToken"}, {"PresetTourToken", "tt:ReferenceToken"}},
			 {{"StateChange", "xsd:boolean"}},
			 true,
			 {{"PresetTour", "tt:PresetTour"}}}};
	for (const auto* verb : {"Invoked", "Reached", "Aborted", "Left"})
		result.push_back({std::string(PresetRoot) + verb,
											{{"PTZConfigurationToken", "tt:ReferenceToken"}},
											{{"PresetToken", "tt:ReferenceToken"}, {"PresetName", "tt:Name"}},
											false,
											{}});
	return result;
}

void ConnectPtzEvents(const std::shared_ptr<ptz::Controller>& controller, const std::shared_ptr<EventSource>& events)
{
	events->AddPropertySnapshot([weak = std::weak_ptr(controller)] {
		if (const auto current = weak.lock())
			return current->Properties();
		return std::vector<NotificationMessage>{};
	});
	controller->Observe([weak = std::weak_ptr(events)](NotificationMessage message) {
		if (const auto source = weak.lock())
			source->Post(std::move(message));
	});
}
} // namespace osrv::event
