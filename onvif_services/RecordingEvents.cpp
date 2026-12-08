#include "RecordingEvents.h"
#include "EventSource.h"
#include "receiver_service.h"
#include "recording_control_service.h"

namespace osrv::event
{
namespace
{
using Change = RecordingArchive::Change;
using Kind = Change::Kind;

const char* Topic(Kind kind)
{
	switch (kind)
	{
	case Kind::CreateRecording: return "tns1:RecordingConfig/CreateRecording";
	case Kind::DeleteRecording: return "tns1:RecordingConfig/DeleteRecording";
	case Kind::CreateTrack: return "tns1:RecordingConfig/CreateTrack";
	case Kind::DeleteTrack: return "tns1:RecordingConfig/DeleteTrack";
	case Kind::DeleteTrackData: return "tns1:RecordingConfig/DeleteTrackData";
	case Kind::RecordingConfiguration: return "tns1:RecordingConfig/RecordingConfiguration";
	case Kind::TrackConfiguration: return "tns1:RecordingConfig/TrackConfiguration";
	case Kind::JobConfiguration: return "tns1:RecordingConfig/RecordingJobConfiguration";
	case Kind::JobState: return "tns1:RecordingConfig/JobState";
	case Kind::ReceiverState: return "tns1:Receiver/ChangeState";
	case Kind::ReceiverFailure: return "tns1:Receiver/ConnectionFailed";
	}
	return "";
}

NotificationMessage Message(const Change& change)
{
	NotificationMessage message;
	message.topic = Topic(change.kind);
	message.utc_time = RecordingUtc(change.time);
	message.property_operation = change.propertyOperation;
	if (!change.recording.empty())
		message.source_item_descriptions.emplace_back("RecordingToken", change.recording);
	if (!change.track.empty())
		message.source_item_descriptions.emplace_back("TrackToken", change.track);

	const auto element = [&](const char* name, const char* qualifiedName, const boost::property_tree::ptree& value) {
		boost::property_tree::ptree item;
		item.put("<xmlattr>.Name", name);
		item.put_child(qualifiedName, value);
		message.data_element_items.push_back(std::move(item));
	};
	switch (change.kind)
	{
	case Kind::RecordingConfiguration:
		element("Configuration", "tt:RecordingConfiguration", RecordingConfigurationXml(*change.configuration));
		break;
	case Kind::TrackConfiguration:
		element("Configuration", "tt:TrackConfiguration", RecordingTrackConfigurationXml(*change.trackConfiguration));
		break;
	case Kind::DeleteTrackData:
		message.data_simple_items = {{"StartTime", RecordingUtc(change.deleted->start)},
			{"EndTime", RecordingUtc(*change.deleted->end)}};
		break;
	case Kind::JobConfiguration:
		message.source_item_descriptions.emplace_back("RecordingJobToken", change.identity);
		element("Configuration", "tt:RecordingJobConfiguration", RecordingJobConfigurationXml(*change.job));
		break;
	case Kind::JobState:
		message.source_item_descriptions.emplace_back("RecordingJobToken", change.identity);
		message.data_simple_items.emplace_back("State", RecordingTransferName(change.jobState->state));
		element("Information", "tt:RecordingJobStateInformation", RecordingJobStateXml(*change.job, *change.jobState));
		break;
	case Kind::ReceiverState:
	case Kind::ReceiverFailure:
		message.source_item_descriptions.emplace_back("ReceiverToken", change.identity);
		if (change.kind == Kind::ReceiverState)
			message.data_simple_items.emplace_back("NewState", change.receiver->state);
		if (const auto uri = ReceiverPublicUri(change.receiver->configuration.uri); !uri.empty() || change.kind == Kind::ReceiverFailure)
			message.data_simple_items.emplace_back("MediaUri", uri);
		break;
	default:
		break;
	}
	return message;
}
} // namespace

std::vector<EventTopicDescription> RecordingEventTopics(bool receiverEnabled)
{
	using Fields = std::vector<std::pair<std::string, std::string>>;
	const Fields recording{{"RecordingToken", "tt:RecordingReference"}};
	const Fields track{{"RecordingToken", "tt:RecordingReference"}, {"TrackToken", "tt:TrackReference"}};
	const Fields job{{"RecordingJobToken", "tt:RecordingJobReference"}};
	const Fields receiver{{"ReceiverToken", "tt:ReferenceToken"}};
	std::vector<EventTopicDescription> topics{
		{Topic(Kind::CreateRecording), recording, {}, false, {}},
		{Topic(Kind::DeleteRecording), recording, {}, false, {}},
		{Topic(Kind::CreateTrack), track, {}, false, {}},
		{Topic(Kind::DeleteTrack), track, {}, false, {}},
		{Topic(Kind::DeleteTrackData), track, {{"StartTime", "xsd:dateTime"}, {"EndTime", "xsd:dateTime"}}, false, {}},
		{Topic(Kind::RecordingConfiguration), recording, {}, false, {{"Configuration", "tt:RecordingConfiguration"}}},
		{Topic(Kind::TrackConfiguration), track, {}, false, {{"Configuration", "tt:TrackConfiguration"}}},
		{Topic(Kind::JobConfiguration), job, {}, false, {{"Configuration", "tt:RecordingJobConfiguration"}}},
		{Topic(Kind::JobState), job, {{"State", "xsd:string"}}, true, {{"Information", "tt:RecordingJobStateInformation"}}}
	};
	if (receiverEnabled)
	{
		topics.push_back({Topic(Kind::ReceiverState), receiver,
			{{"NewState", "tt:ReceiverState"}, {"MediaUri", "tt:MediaUri"}}, false, {}});
		topics.push_back({Topic(Kind::ReceiverFailure), receiver, {{"MediaUri", "tt:MediaUri"}}, false, {}});
	}
	return topics;
}

void ConnectRecordingEvents(const std::shared_ptr<RecordingArchive>& archive, const std::shared_ptr<EventSource>& events,
							bool receiverEnabled)
{
	events->AddPropertySnapshot([weak = std::weak_ptr(archive)] {
		std::vector<NotificationMessage> result;
		if (const auto current = weak.lock())
			for (const auto& change : current->JobStateSnapshot())
				result.push_back(Message(change));
		return result;
	});
	archive->Observe([weak = std::weak_ptr(events), receiverEnabled](Change change) {
		if (!receiverEnabled && (change.kind == Kind::ReceiverState || change.kind == Kind::ReceiverFailure))
			return;
		if (const auto source = weak.lock())
			source->Post(Message(change));
	});
}
} // namespace osrv::event
