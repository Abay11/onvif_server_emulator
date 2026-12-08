#include "recording_control_service.h"
#include "../Server.h"
#include "../onvif/OnvifRequest.h"
#include "../onvif/RecordingArchive.h"
#include "../utility/ChannelTopology.h"
#include "../utility/ForwardAudio.h"
#include "../utility/HttpHelper.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/MetadataConfiguration.h"
#include "../utility/SoapHelper.h"
#include "../utility/VideoEncoding.h"
#include "../utility/XmlParser.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <regex>
#include <set>

#include <boost/property_tree/xml_parser.hpp>
#include <glib.h>

namespace osrv
{
namespace
{
using Archive = RecordingArchive;
using Entry = Archive::Entry;
using Tree = Archive::Tree;
using utility::soap::ArgumentReader;
using utility::soap::RequestFault;
using utility::soap::TypesNamespace;
const auto& Namespace = SERVICE_URI::RECORDING;

std::string Trim(std::string value)
{
	const auto first = value.find_first_not_of(" \t\n\r");
	return first == std::string::npos ? std::string{} :
		value.substr(first, value.find_last_not_of(" \t\n\r") - first + 1);
}

void BadConfiguration(const char* message)
{
	throw Archive::Fault(Archive::Error::BadConfiguration, message);
}

void ParseRetention(Archive::Configuration& configuration, std::string text)
{
	text = Trim(std::move(text));
	const bool negative = text.starts_with('-');
	if (negative)
		text.erase(0, 1);
	static const std::regex syntax(R"(^P(?:(\d+)Y)?(?:(\d+)M)?(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)(?:\.(\d+))?S)?)?$)");
	std::smatch parts;
	if (!std::regex_match(text, parts, syntax) || text == "P" || text.back() == 'T')
		BadConfiguration("Invalid maximum retention duration");
	const auto number = [&](std::size_t part, std::uint64_t maximum) {
		std::uint64_t value = 0;
		const auto digits = parts[part].str();
		if (!digits.empty())
		{
			const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), value);
			if (result.ec != std::errc{} || value > maximum)
				BadConfiguration("Retention exceeds the supported duration");
		}
		return value;
	};
	constexpr std::uint64_t maxSeconds = 86400 * std::uint64_t{366000};
	const auto seconds = number(3, 366000) * 86400 + number(4, maxSeconds / 3600) * 3600 +
		number(5, maxSeconds / 60) * 60 + number(6, maxSeconds);
	const auto months = number(1, 1000) * 12 + number(2, 12000);
	auto fraction = parts[7].str();
	if (fraction.size() > 6 && fraction.find_first_not_of('0', 6) != std::string::npos)
		BadConfiguration("Retention must be expressible in whole microseconds");
	fraction.resize(6, '0');
	const auto micros = std::stoul(fraction);
	if (seconds > maxSeconds || months > 12000 || (negative && (seconds || months || micros)))
		BadConfiguration("Retention exceeds the supported duration");
	configuration.retention = std::chrono::microseconds{seconds * 1000000 + micros};
	configuration.retentionMonths = static_cast<unsigned>(months);
}

std::string Retention(const Archive::Configuration& configuration)
{
	const auto ticks = configuration.retention.count();
	std::string result = "P";
	if (configuration.retentionMonths)
		result += std::to_string(configuration.retentionMonths) + "M";
	if (ticks || !configuration.retentionMonths)
	{
		result += "T" + std::to_string(ticks / 1000000);
		if (const auto fraction = ticks % 1000000)
		{
			auto digits = std::to_string(fraction + 1000000).substr(1);
			digits.resize(digits.find_last_not_of('0') + 1);
			result += "." + digits;
		}
		result += "S";
	}
	return result;
}

Archive::Configuration ReadConfiguration(ArgumentReader config)
{
	config.Contents();
	auto source = config.Required("Source", TypesNamespace);
	source.Contents();
	Archive::Configuration result;
	result.sourceId = Trim(source.Required("SourceId", TypesNamespace).Text());
	result.name = source.Required("Name", TypesNamespace).Text(64);
	result.location = source.Required("Location", TypesNamespace).Text();
	result.description = source.Required("Description", TypesNamespace).Text();
	result.address = Trim(source.Required("Address", TypesNamespace).Text());
	if (auto token = source.Optional("VideoSourceToken", TypesNamespace))
		result.videoSource = token->Text(64);
	source.Finish();
	result.content = config.Required("Content", TypesNamespace).Text();
	ParseRetention(result, config.Required("MaximumRetentionTime", TypesNamespace).Text(250));
	if (config.Optional("Target", TypesNamespace))
		throw metadata::Fault("UnsupportedStorageStrategy", "Only the local synthetic archive is supported");
	config.Finish();
	return result;
}

Tree Configuration(const Archive::Configuration& config)
{
	Tree result, source;
	source.put("tt:SourceId", config.sourceId);
	source.put("tt:Name", config.name);
	source.put("tt:Location", config.location);
	source.put("tt:Description", config.description);
	source.put("tt:Address", config.address);
	if (!config.videoSource.empty())
		source.put("tt:VideoSourceToken", config.videoSource);
	result.put_child("tt:Source", source);
	result.put("tt:Content", config.content);
	result.put("tt:MaximumRetentionTime", Retention(config));
	return result;
}

std::pair<std::string, std::string> ReadTrack(ArgumentReader config)
{
	config.Contents();
	auto type = config.Required("TrackType", TypesNamespace).Text();
	auto description = config.Required("Description", TypesNamespace).Text();
	config.Finish();
	if (type != "Video" && type != "Audio" && type != "Metadata" && type != "Extended")
		BadConfiguration("Invalid track type");
	return {std::move(type), std::move(description)};
}

Tree TrackConfiguration(const Archive::Track& track)
{
	Tree result;
	result.put("tt:TrackType", track.type);
	result.put("tt:Description", track.description);
	return result;
}

bool ActiveMode(std::string mode, bool setting)
{
	if (mode == "Active")
		return true;
	if (mode == "Idle")
		return false;
	if (setting)
		throw metadata::Fault("BadMode", "Invalid recording job mode");
	BadConfiguration("Invalid recording job mode");
	return false;
}

std::optional<std::string> DefaultReceiverUri(const ServerConfigs& configs)
{
	if (configs.receiver_enabled)
		return configs.LocalRtspAddress() + "Live&HighStream";
	return std::nullopt;
}

Archive::JobRecord ReadJob(ArgumentReader config)
{
	config.Contents();
	Archive::JobRecord job;
	job.recording = config.Required("RecordingToken", TypesNamespace).Text(64);
	job.active = ActiveMode(config.Required("Mode", TypesNamespace).Text(), false);
	auto priority = Trim(config.Required("Priority", TypesNamespace).Text());
	if (priority.starts_with('+'))
		priority.erase(0, 1);
	int value = 0;
	const auto [end, error] = std::from_chars(priority.data(), priority.data() + priority.size(), value);
	if (error != std::errc{} || end != priority.data() + priority.size() || value < 0)
		BadConfiguration("Invalid recording job priority");
	job.priority = static_cast<unsigned>(value);

	while (auto item = config.Optional("Source", TypesNamespace))
	{
		item->Contents();
		Archive::JobSource source;
		if (auto reference = item->Optional("SourceToken", TypesNamespace))
		{
			reference->Contents(true);
			const auto kind = reference->Node().get<std::string>("<xmlattr>.Type", "http://www.onvif.org/ver10/schema/Receiver");
			if (kind == "http://www.onvif.org/ver10/schema/Receiver")
				source.kind = Archive::JobSource::Kind::Receiver;
			else if (kind != "http://www.onvif.org/ver10/schema/Profile")
				BadConfiguration("Unsupported recording job source type");
			source.token = reference->Required("Token", TypesNamespace).Text(64);
			reference->Finish();
		}
		if (auto automatic = item->Optional("AutoCreateReceiver", TypesNamespace))
		{
			const auto flag = Trim(automatic->Text());
			if (flag != "true" && flag != "false" && flag != "1" && flag != "0")
				BadConfiguration("Invalid AutoCreateReceiver value");
			source.autoCreate = flag == "true" || flag == "1";
		}
		while (auto track = item->Optional("Tracks", TypesNamespace))
		{
			track->Contents();
			auto tag = track->Required("SourceTag", TypesNamespace).Text();
			auto token = track->Required("Destination", TypesNamespace).Text(64);
			track->Finish();
			source.tracks.push_back({std::move(tag), std::move(token)});
		}
		item->Finish();
		job.sources.push_back(std::move(source));
	}
	config.Finish();
	return job;
}

Tree SourceReference(const Archive::JobSource& input)
{
	Tree source;
	source.put("<xmlattr>.Type", input.kind == Archive::JobSource::Kind::Receiver ?
		"http://www.onvif.org/ver10/schema/Receiver" : "http://www.onvif.org/ver10/schema/Profile");
	source.put("tt:Token", input.token);
	return source;
}

Tree JobConfiguration(const Archive::JobRecord& job)
{
	Tree result;
	result.put("tt:RecordingToken", job.recording);
	result.put("tt:Mode", job.active ? "Active" : "Idle");
	result.put("tt:Priority", job.priority);
	for (const auto& input : job.sources)
	{
		Tree source;
		source.put_child("tt:SourceToken", SourceReference(input));
		for (const auto& track : input.tracks)
		{
			Tree mapping;
			mapping.put("tt:SourceTag", track.sourceTag);
			mapping.put("tt:Destination", track.destination);
			source.add_child("tt:Tracks", mapping);
		}
		result.add_child("tt:Source", source);
	}
	return result;
}

const char* StateName(Archive::Transfer state)
{
	switch (state)
	{
	case Archive::Transfer::Active: return "Active";
	case Archive::Transfer::PartiallyActive: return "PartiallyActive";
	case Archive::Transfer::Error: return "Error";
	case Archive::Transfer::Idle: return "Idle";
	}
	return "Idle";
}

Tree JobState(const Archive::JobRecord& job, const Archive::JobState& state)
{
	Tree result;
	result.put("tt:RecordingToken", job.recording);
	result.put("tt:State", StateName(state.state));
	for (const auto& input : state.sources)
	{
		Tree source, tracks;
		source.put_child("tt:SourceToken", SourceReference(input.source));
		source.put("tt:State", StateName(input.state));
		for (const auto& track : input.tracks)
		{
			Tree item;
			item.put("tt:SourceTag", track.mapping.sourceTag);
			item.put("tt:Destination", track.mapping.destination);
			if (!track.error.empty())
				item.put("tt:Error", track.error);
			item.put("tt:State", StateName(track.state));
			tracks.add_child("tt:Track", item);
		}
		source.put_child("tt:Tracks", tracks);
		result.add_child("tt:Sources", source);
	}
	return result;
}

Tree Options(const Entry& entry, IOnvifServer& server)
{
	Tree options;
	options.put("trc:Job.<xmlattr>.Spare", server.GetServerConfigs()->archive->SpareJobs(entry.token));
	std::string compatible;
	for (const auto& source : server.RecordingSources())
		if (std::ranges::any_of(entry.tracks, [&](const auto& pair) {
			return Archive::CanSupply(source, pair.second);
		}))
		{
			if (!compatible.empty())
				compatible += ' ';
			compatible += source.profile;
		}
	options.put("trc:Job.<xmlattr>.CompatibleSources", compatible);
	for (const auto* type : {"Video", "Audio", "Metadata"})
		options.put(std::string("trc:Track.<xmlattr>.Spare") + type,
			std::ranges::none_of(entry.tracks, [&](const auto& pair) { return pair.second.type == type; }) ? 1 : 0);
	options.put("trc:Track.<xmlattr>.SpareTotal", 3 - entry.tracks.size());
	return options;
}

const char* FaultDetail(Archive::Error error)
{
	switch (error)
	{
	case Archive::Error::NoRecording: return "ter:NoRecording";
	case Archive::Error::NoTrack: return "ter:NoTrack";
	case Archive::Error::NoJob: return "ter:NoRecordingJob";
	case Archive::Error::NoReceiver: return "ter:UnknownToken";
	case Archive::Error::MaxRecordings: return "ter:MaxRecordings";
	case Archive::Error::MaxTracks: return "ter:MaxTracks";
	case Archive::Error::MaxJobs: return "ter:MaxRecordingJobs";
	case Archive::Error::MaxReceivers: return "ter:MaxReceivers";
	case Archive::Error::ReceiverInUse: return "ter:CannotDeleteReceiver";
	case Archive::Error::BadConfiguration: return "ter:BadConfiguration";
	}
	return "ter:BadConfiguration";
}

class Request : public OnvifRequestBase
{
public:
	Request(const std::string& operation, auth::SECURITY_LEVELS access, const std::map<std::string, std::string>& ns,
					const std::shared_ptr<Tree>& config, IOnvifServer& server)
			: OnvifRequestBase(operation, access, ns, config), server_(server)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		using namespace utility::soap;
		auto envelope = getEnvelopeTree(ns_);
		auto& body = envelope.add_child("s:Body", {});
		auto* writer = utility::http::NoErrorDefaultWriter;
		try
		{
			Tree document;
			pt::read_xml(request->content, document, pt::xml_parser::no_comments);
			const auto operation = ReadOperation(document, name(), Namespace);
			const auto type = request->header.find("Content-Type");
			const auto contentType = type == request->header.end() ? std::string_view{} : type->second;
			if (!CheckAction(operation, contentType, Namespace + "/" + name()))
			{
				AddFault(body, "s:Sender", "ter:ActionNotSupported", "", "SOAP action does not match the operation");
				writer = utility::http::ClientErrorDefaultWriter;
			}
			else
				body.add_child("trc:" + name() + "Response", Run(ArgumentReader(operation)));
		}
		catch (RequestFault fault)
		{
			AddRequestFault(body, fault);
			writer = utility::http::ClientErrorDefaultWriter;
		}
		catch (const Archive::Fault& fault)
		{
			using Error = Archive::Error;
			const bool capacity = fault.reason == Error::MaxRecordings || fault.reason == Error::MaxTracks ||
				fault.reason == Error::MaxJobs || fault.reason == Error::MaxReceivers;
			AddFault(body, capacity ? "s:Receiver" : "s:Sender", capacity ? "ter:Action" : "ter:InvalidArgVal",
				FaultDetail(fault.reason), fault.what());
			writer = capacity ? utility::http::ServerErrorDefaultWriter : utility::http::ClientErrorDefaultWriter;
		}
		catch (const metadata::Fault& fault)
		{
			const bool storage = fault.detail == "UnsupportedStorageStrategy";
			AddFault(body, storage ? "s:Receiver" : "s:Sender", storage ? "ter:Action" : "ter:InvalidArgVal",
				"ter:" + fault.detail, fault.what());
			writer = storage ? utility::http::ServerErrorDefaultWriter : utility::http::ClientErrorDefaultWriter;
		}
		Tree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(), writer);
	}

private:
	Tree Run(ArgumentReader args)
	{
		auto& archive = *server_.GetServerConfigs()->archive;
		Tree result;
		const auto& operation = name();
		if (operation == "GetServiceCapabilities")
		{
			args.Finish();
			result.put_child("trc:Capabilities", *server_.GetServerConfigs()->recording_capabilities);
		}
		else if (operation == "GetRecordings")
		{
			args.Finish();
			for (const auto& entry : archive.Snapshot())
			{
				Tree item, tracks;
				item.put("tt:RecordingToken", entry.token);
				item.put_child("tt:Configuration", Configuration(entry.configuration));
				for (const auto& [token, config] : entry.tracks)
				{
					Tree track;
					track.put("tt:TrackToken", token);
					track.put_child("tt:Configuration", TrackConfiguration(config));
					tracks.add_child("tt:Track", track);
				}
				item.put_child("tt:Tracks", tracks);
				result.add_child("trc:RecordingItem", item);
			}
		}
		else if (operation == "CreateRecording")
		{
			auto config = ReadConfiguration(args.Required("RecordingConfiguration", Namespace));
			args.Finish();
			result.put("trc:RecordingToken", archive.CreateRecording(std::move(config)));
		}
		else if (operation == "GetRecordingJobs")
		{
			args.Finish();
			for (const auto& job : archive.Jobs())
			{
				Tree item;
				item.put("tt:JobToken", job.token);
				item.put_child("tt:JobConfiguration", JobConfiguration(job));
				result.add_child("trc:JobItem", item);
			}
		}
		else if (operation == "CreateRecordingJob")
		{
			auto config = ReadJob(args.Required("JobConfiguration", Namespace));
			args.Finish();
			const auto job = archive.CreateJob(std::move(config), DefaultReceiverUri(*server_.GetServerConfigs()));
			result.put("trc:JobToken", job.token);
			result.put_child("trc:JobConfiguration", JobConfiguration(job));
		}
		else if (operation.find("Job") != std::string::npos)
		{
			const auto token = args.Required("JobToken", Namespace).Text(64);
			if (operation == "SetRecordingJobConfiguration")
			{
				auto config = ReadJob(args.Required("JobConfiguration", Namespace));
				args.Finish();
				result.put_child("trc:JobConfiguration", JobConfiguration(archive.SetJobConfiguration(
					token, std::move(config), DefaultReceiverUri(*server_.GetServerConfigs()))));
			}
			else if (operation == "SetRecordingJobMode")
			{
				const auto mode = ActiveMode(args.Required("Mode", Namespace).Text(), true);
				args.Finish();
				archive.SetJobMode(token, mode);
			}
			else
			{
				args.Finish();
				if (operation == "DeleteRecordingJob")
					archive.DeleteJob(token);
				else if (operation == "GetRecordingJobState")
					result.put_child("trc:State", JobState(archive.GetJob(token), archive.GetJobState(token)));
				else
					result.put_child("trc:JobConfiguration", JobConfiguration(archive.GetJob(token)));
			}
		}
		else
		{
			const auto token = args.Required("RecordingToken", Namespace).Text(64);
			std::string track;
			if (operation == "GetTrackConfiguration" || operation == "SetTrackConfiguration" || operation == "DeleteTrack")
				track = args.Required("TrackToken", Namespace).Text(64);
			if (operation == "SetRecordingConfiguration")
			{
				auto config = ReadConfiguration(args.Required("RecordingConfiguration", Namespace));
				args.Finish();
				archive.SetRecordingConfiguration(token, std::move(config));
			}
			else if (operation == "CreateTrack" || operation == "SetTrackConfiguration")
			{
				auto [type, description] = ReadTrack(args.Required("TrackConfiguration", Namespace));
				args.Finish();
				if (operation == "CreateTrack")
					result.put("trc:TrackToken", archive.CreateTrack(token, type, std::move(description)));
				else
					archive.SetTrackDescription(token, track, std::move(description));
			}
			else
			{
				args.Finish();
				if (operation == "DeleteTrack")
					archive.DeleteTrack(token, track);
				else if (operation == "DeleteRecording")
				{
					archive.DeleteRecording(token);
					if (server_.GetServerConfigs()->remove_replay)
						server_.GetServerConfigs()->remove_replay(token);
				}
				else
				{
					const auto entry = archive.Recording(token);
					if (!entry)
						throw Archive::Fault(Archive::Error::NoRecording, "Recording does not exist");
					if (operation == "GetRecordingOptions")
						result.put_child("trc:Options", Options(*entry, server_));
					else if (operation == "GetRecordingConfiguration")
						result.put_child("trc:RecordingConfiguration", Configuration(entry->configuration));
					else
					{
						const auto item = entry->tracks.find(track);
						if (item == entry->tracks.end())
							throw Archive::Fault(Archive::Error::NoTrack, "Track does not exist in this recording");
						result.put_child("trc:TrackConfiguration", TrackConfiguration(item->second));
					}
				}
			}
		}
		return result;
	}

	IOnvifServer& server_;
};
} // namespace

RecordingArchive::Tree RecordingConfigurationXml(const RecordingArchive::Configuration& configuration)
{
	return Configuration(configuration);
}

RecordingArchive::Tree RecordingTrackConfigurationXml(const RecordingArchive::Track& track)
{
	return TrackConfiguration(track);
}

RecordingArchive::Tree RecordingJobConfigurationXml(const RecordingArchive::JobRecord& job)
{
	return JobConfiguration(job);
}

RecordingArchive::Tree RecordingJobStateXml(const RecordingArchive::JobRecord& job, const RecordingArchive::JobState& state)
{
	return JobState(job, state);
}

RecordingArchive::Tree RecordingControlCapabilities(const utility::media::ChannelTopology& topology,
		const std::vector<RecordingArchive::Entry>& saved, std::size_t standaloneCapacity, bool receiverEnabled)
{
	using namespace utility::media;
	std::set<std::string> channels;
	std::set<std::string_view> audioVariants, audioEncodings;
	int audioRate = 0;
	const auto includeAudio = [&](const AudioFormat& format) {
		audioEncodings.insert(format.legacyEncoding);
		audioRate = std::max(audioRate, format.bitrate);
	};

	const Tree empty;
	for (const auto& [_, channel] : topology.Channels())
	{
		channels.insert(channel.get<std::string>("token"));
		const auto& media = channel.get_child("media");
		if (media.get_child("VideoSource").empty() || media.get_child("VideoEncoder").empty() ||
				media.get_child("AudioSource").empty())
			continue;
		for (const auto& [unused, encoder] : media.get_child("AudioEncoder", empty))
			audioVariants.insert(ResolveAudioFormat(encoder).variant);
	}
	for (const auto& format : ForwardAudioFormats)
		if (audioVariants.contains(format.variant))
			includeAudio(format);

	for (const auto& entry : saved)
	{
		if (!entry.source.channel.empty())
			channels.insert(entry.source.channel);
		if (!entry.source.audio)
			continue;
		try
		{
			const auto& audio = *entry.source.audio;
			const auto& format = ResolveAudioFormat(audio);
			// Replay uses the wire encoding from the saved descriptor.
			if (audio.get<std::string>("Encoding") == format.media2Encoding)
				includeAudio(format);
		}
		catch (const std::invalid_argument&)
		{
			// Older descriptors can reference audio settings the current server cannot play.
		}
		catch (const boost::property_tree::ptree_error&)
		{
			// The archive can still supply its recording identity.
		}
	}
	if (receiverEnabled)
		for (const auto& format : ForwardAudioFormats)
			includeAudio(format);

	std::string encodings = VideoEncoding;
	for (const auto encoding : audioEncodings)
		encodings.append(" ").append(encoding);

	constexpr auto videoBitsPerSecond =
			std::uint64_t{MaxRtpJpegDimension} * MaxRtpJpegDimension * MaxJpegFrameRate * 24;
	constexpr auto metadataKbps = 1u;
	const auto rate = (videoBitsPerSecond + 999) / 1000 + audioRate + metadataKbps;
	const auto recordingSlots = channels.size() + standaloneCapacity;

	Tree capabilities;
	capabilities.put("<xmlattr>.DynamicRecordings", true);
	capabilities.put("<xmlattr>.DynamicTracks", true);
	capabilities.put("<xmlattr>.Options", true);
	capabilities.put("<xmlattr>.MetadataRecording", true);
	capabilities.put("<xmlattr>.Encoding", encodings);
	capabilities.put("<xmlattr>.MaxRate", rate);
	capabilities.put("<xmlattr>.MaxTotalRate", rate * recordingSlots);
	capabilities.put("<xmlattr>.MaxRecordings", recordingSlots);
	capabilities.put("<xmlattr>.MaxRecordingJobs", recordingSlots * RecordingArchive::JobsPerRecording);
	return capabilities;
}

RecordingControlService::RecordingControlService(const std::string& uri, const std::string& name,
																								 std::shared_ptr<IOnvifServer> server)
		: IOnvifService(uri, name, server)
{
	for (const auto* operation : {"GetRecordings", "GetRecordingConfiguration", "GetTrackConfiguration", "GetRecordingOptions",
																"GetRecordingJobs", "GetRecordingJobConfiguration", "GetRecordingJobState"})
		requestHandlers_.push_back(std::make_shared<Request>(operation, auth::SECURITY_LEVELS::READ_MEDIA, xml_namespaces_,
																												 configs_ptree_, *server));
	requestHandlers_.push_back(std::make_shared<Request>("GetServiceCapabilities", auth::SECURITY_LEVELS::PRE_AUTH,
																											 xml_namespaces_, configs_ptree_, *server));
	for (const auto* operation : {"CreateRecording", "SetRecordingConfiguration", "DeleteRecording",
																"CreateTrack", "SetTrackConfiguration", "DeleteTrack", "CreateRecordingJob",
																"SetRecordingJobConfiguration", "DeleteRecordingJob", "SetRecordingJobMode"})
		requestHandlers_.push_back(std::make_shared<Request>(operation, auth::SECURITY_LEVELS::ACTUATE, xml_namespaces_,
																												 configs_ptree_, *server));
}
} // namespace osrv
