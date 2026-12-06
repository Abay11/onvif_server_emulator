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
#include <cstdint>
#include <set>

#include <boost/property_tree/xml_parser.hpp>
#include <glib.h>

namespace osrv
{
namespace
{
using Entry = RecordingArchive::Entry;
using Tree = RecordingArchive::Tree;

Tree SourceReference(const std::string& profile)
{
	Tree source;
	source.put("<xmlattr>.Type", "http://www.onvif.org/ver10/schema/Profile");
	source.put("tt:Token", profile);
	return source;
}

Tree TrackConfiguration(const std::string& type)
{
	Tree result;
	result.put("tt:TrackType", type);
	result.put("tt:Description", "Synthetic " + type);
	return result;
}

Tree JobConfiguration(const Entry& entry)
{
	Tree result, source;
	result.put("tt:RecordingToken", entry.token);
	result.put("tt:Mode", entry.active ? "Active" : "Idle");
	result.put("tt:Priority", 0);
	source.put_child("tt:SourceToken", SourceReference(entry.source.profile));
	for (const auto& track : RecordingTracks(entry.source))
	{
		Tree mapping;
		mapping.put("tt:SourceTag", track);
		mapping.put("tt:Destination", track);
		source.add_child("tt:Tracks", mapping);
	}
	result.put_child("tt:Source", source);
	return result;
}

Tree JobState(const Entry& entry, RecordingArchive::Time now)
{
	Tree result, source, tracks;
	const bool transferring = entry.active && !entry.intervals.empty() && !entry.intervals.back().end &&
							  (!entry.phase || now < entry.phase->end);
	const auto state = transferring ? "Active" : "Idle";
	result.put("tt:RecordingToken", entry.token);
	result.put("tt:State", state);
	source.put_child("tt:SourceToken", SourceReference(entry.source.profile));
	source.put("tt:State", state);
	for (const auto& track : RecordingTracks(entry.source))
	{
		Tree item;
		item.put("tt:SourceTag", track);
		item.put("tt:Destination", track);
		item.put("tt:State", state);
		tracks.add_child("tt:Track", item);
	}
	source.put_child("tt:Tracks", tracks);
	result.put_child("tt:Sources", source);
	return result;
}

Tree Configuration(const Entry& entry)
{
	Tree result;
	result.put_child("tt:Source", RecordingSourceXml(entry.source));
	result.put("tt:Content", "Synthetic recording");
	result.put("tt:MaximumRetentionTime", "PT0S");
	return result;
}

std::string RecordingToken(const utility::soap::OperationRequest& request)
{
	using namespace utility::soap;
	auto arguments = Elements(*request.operation);
	const auto token = arguments.begin();
	if (token == arguments.end() || std::next(token) != arguments.end())
		throw RequestFault::InvalidArgs;

	const auto& value = token->second;
	if (!Matches(*token, "RecordingToken", SERVICE_URI::RECORDING,
			{&value, request.operation, request.body, request.envelope}))
		throw RequestFault::TagMismatch;

	const auto& text = value.data();
	if (HasAttributes(value) || !Elements(value).empty() || !g_utf8_validate(text.data(), text.size(), nullptr) ||
			g_utf8_strlen(text.data(), text.size()) > 64)
		throw RequestFault::InvalidArgs;
	return text;
}

Tree Options(const Entry& entry, const IOnvifServer& server)
{
	Tree options;
	options.put("trc:Job.<xmlattr>.Spare", 0);
	options.put("trc:Job.<xmlattr>.CompatibleSources",
			server.RecordingProfileAvailable(entry.source.channel, entry.source.profile) ? entry.source.profile : "");
	for (const auto* attribute : {"SpareTotal", "SpareVideo", "SpareAudio", "SpareMetadata"})
		options.put(std::string("trc:Track.<xmlattr>.") + attribute, 0);
	return options;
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
		Tree document;
		pt::read_xml(request->content, document, pt::xml_parser::no_comments);
		const auto prefix = "Envelope.Body." + name() + ".";
		auto argument = [&](const char* field) { return exns::find_hierarchy(prefix + field, document); };
		auto& archive = *server_.GetServerConfigs()->archive;
		Tree result;
		std::optional<utility::soap::RequestFault> fault;
		if (name() == "GetServiceCapabilities" || name() == "GetRecordingOptions")
		{
			using namespace utility::soap;
			try
			{
				const auto request = ReadOperation(document, name(), SERVICE_URI::RECORDING);
				if (name() == "GetServiceCapabilities")
				{
					if (!Elements(*request.operation).empty())
						throw RequestFault::InvalidArgs;
					result.put_child("trc:Capabilities", *server_.GetServerConfigs()->recording_capabilities);
				}
				else
				{
					const auto entry = archive.Recording(RecordingToken(request));
					if (!entry)
						throw metadata::Fault("NoRecording", "The recording does not exist");
					result.put_child("trc:Options", Options(*entry, server_));
				}
			}
			catch (RequestFault error)
			{
				fault = error;
			}
		}
		else if (name() == "GetRecordings" || name() == "GetRecordingJobs")
		{
			for (const auto& entry : archive.Snapshot())
			{
				Tree item;
				if (name() == "GetRecordings")
				{
					item.put("tt:RecordingToken", entry.token);
					item.put_child("tt:Configuration", Configuration(entry));
					Tree tracks;
					for (const auto& type : RecordingTracks(entry.source))
					{
						Tree track;
						track.put("tt:TrackToken", type);
						track.put_child("tt:Configuration", TrackConfiguration(type));
						tracks.add_child("tt:Track", track);
					}
					item.put_child("tt:Tracks", tracks);
					result.add_child("trc:RecordingItem", item);
				}
				else
				{
					item.put("tt:JobToken", entry.jobToken);
					item.put_child("tt:JobConfiguration", JobConfiguration(entry));
					result.add_child("trc:JobItem", item);
				}
			}
		}
		else if (name() == "GetRecordingConfiguration" || name() == "GetTrackConfiguration")
		{
			const auto entry = archive.Recording(argument("RecordingToken"));
			if (!entry)
				throw metadata::Fault("NoRecording", "The recording does not exist");
			if (name() == "GetRecordingConfiguration")
				result.put_child("trc:RecordingConfiguration", Configuration(*entry));
			else
			{
				const auto track = argument("TrackToken");
				const auto tracks = RecordingTracks(entry->source);
				if (std::ranges::find(tracks, track) == tracks.end())
					throw metadata::Fault("NoTrack", "The track does not exist");
				result.put_child("trc:TrackConfiguration", TrackConfiguration(track));
			}
		}
		else
		{
			const auto entry = archive.Job(argument("JobToken"));
			if (!entry)
				throw metadata::Fault("NoRecordingJob", "The recording job does not exist");
			if (name() == "GetRecordingJobState")
				result.put_child("trc:State", JobState(*entry, archive.Now()));
			else if (name() == "GetRecordingJobConfiguration")
				result.put_child("trc:JobConfiguration", JobConfiguration(*entry));
			else
			{
				const auto mode = argument("Mode");
				if (mode != "Idle" && mode != "Active")
					throw metadata::Fault("BadMode", "The requested recording job mode is invalid");
				try
				{
					archive.SetJobMode(entry->jobToken, mode == "Active", [&](const auto& channel, const auto& profile) {
						return server_.RecordingProfileAvailable(channel, profile);
					});
				}
				catch (const std::invalid_argument&)
				{
					throw configuration_conflict();
				}
			}
		}
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		auto& body = envelope.add_child("s:Body", {});
		if (fault)
			utility::soap::AddRequestFault(body, *fault);
		else
			body.add_child("trc:" + name() + "Response", result);
		Tree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(),
				fault ? utility::http::ClientErrorDefaultWriter : utility::http::NoErrorDefaultWriter);
	}

private:
	IOnvifServer& server_;
};
} // namespace

RecordingArchive::Tree RecordingControlCapabilities(const utility::media::ChannelTopology& topology,
		const std::vector<RecordingArchive::Entry>& saved)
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

	std::string encodings = VideoEncoding;
	for (const auto encoding : audioEncodings)
		encodings.append(" ").append(encoding);

	constexpr auto videoBitsPerSecond =
			std::uint64_t{MaxRtpJpegDimension} * MaxRtpJpegDimension * MaxJpegFrameRate * 24;
	constexpr auto metadataKbps = 1u;
	const auto rate = (videoBitsPerSecond + 999) / 1000 + audioRate + metadataKbps;

	Tree capabilities;
	capabilities.put("<xmlattr>.DynamicRecordings", false);
	capabilities.put("<xmlattr>.DynamicTracks", false);
	capabilities.put("<xmlattr>.Options", true);
	capabilities.put("<xmlattr>.MetadataRecording", true);
	capabilities.put("<xmlattr>.Encoding", encodings);
	capabilities.put("<xmlattr>.MaxRate", rate);
	capabilities.put("<xmlattr>.MaxTotalRate", rate * channels.size());
	capabilities.put("<xmlattr>.MaxRecordings", channels.size());
	capabilities.put("<xmlattr>.MaxRecordingJobs", channels.size());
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
	requestHandlers_.push_back(std::make_shared<Request>("SetRecordingJobMode", auth::SECURITY_LEVELS::ACTUATE,
																											 xml_namespaces_, configs_ptree_, *server));
}
} // namespace osrv
