#pragma once

#include "event_service.h"

namespace osrv::ptz
{
class Controller;
}

namespace osrv::event
{
inline constexpr auto PtzTopicNamespace = "urn:onvif-server-emulator:topics";
std::vector<EventTopicDescription> PtzEventTopics();
void ConnectPtzEvents(const std::shared_ptr<ptz::Controller>& controller, const std::shared_ptr<EventSource>& events);
} // namespace osrv::event
