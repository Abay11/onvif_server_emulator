#pragma once

#include "../onvif/RecordingArchive.h"
#include "event_service.h"

namespace osrv::event
{
std::vector<EventTopicDescription> RecordingEventTopics(bool receiverEnabled);
void ConnectRecordingEvents(const std::shared_ptr<RecordingArchive>& archive, const std::shared_ptr<EventSource>& events,
							bool receiverEnabled);
} // namespace osrv::event
