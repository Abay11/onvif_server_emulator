#include "recording_search_service.h"
#include "../Server.h"
#include "../onvif/OnvifRequest.h"
#include "../onvif/RecordingArchive.h"
#include "../utility/ForwardAudio.h"
#include "../utility/HttpHelper.h"
#include "../utility/MetadataConfiguration.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/SoapHelper.h"
#include "../utility/StreamTransport.h"
#include "../utility/VideoEncoding.h"
#include "../utility/XmlParser.h"

#include <boost/algorithm/string/trim.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <glib.h>

#include <algorithm>
#include <limits>
#include <mutex>
#include <regex>
#include <set>
#include <tuple>

namespace osrv
{
boost::property_tree::ptree RecordingSearchCapabilities()
{
	boost::property_tree::ptree capabilities;
	capabilities.put("<xmlattr>.MetadataSearch", false);
	capabilities.put("<xmlattr>.GeneralStartEvents", false);
	return capabilities;
}

namespace
{
using Tree = RecordingArchive::Tree;
using Entry = RecordingArchive::Entry;
using Time = RecordingArchive::Time;
using Steady = std::chrono::steady_clock;
using View = RecordingArchive::View;
using Span = RecordingArchive::Span;
using Namespaces = std::map<std::string, std::string>;
constexpr auto TopicNamespace = "http://www.onvif.org/ver10/topics";
constexpr auto NotificationNamespace = "http://docs.oasis-open.org/wsn/b-2";

Tree TrackInformation(const RecordingArchive::Track& track, const std::vector<Span>& coverage)
{
	Tree result;
	result.put("tt:TrackToken", track.token);
	result.put("tt:TrackType", track.type);
	result.put("tt:Description", track.description);
	result.put("tt:DataFrom", RecordingUtc(coverage.front().start));
	result.put("tt:DataTo", RecordingUtc(coverage.back().end));
	return result;
}

Tree Information(const View& view, const Entry& entry, const std::vector<Span>& coverage)
{
	Tree result;
	result.put("tt:RecordingToken", entry.token);
	result.put_child("tt:Source", RecordingSourceXml(entry.configuration));
	if (!coverage.empty())
	{
		result.put("tt:EarliestRecording", RecordingUtc(coverage.front().start));
		result.put("tt:LatestRecording", RecordingUtc(coverage.back().end));
	}
	result.put("tt:Content", entry.configuration.content);
	for (const auto& [_, track] : entry.tracks)
		if (const auto spans = view.Coverage(entry, track); !spans.empty())
			result.add_child("tt:Track", TrackInformation(track, spans));
	const auto stopped = std::ranges::any_of(entry.modeHistory, &RecordingArchive::ModeChange::active);
	result.put("tt:RecordingStatus", entry.recordingActive ? "Recording" :
		(stopped || !coverage.empty() ? "Stopped" : "Initiated"));
	return result;
}

Time AttributeTime(std::string text)
{
	boost::trim(text);
	static const std::regex stamp(
			R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]+)?(Z|[+-]((0[0-9]|1[0-3]):[0-5][0-9]|14:00))?$)");
	if (text.size() > 128 || !std::regex_match(text, stamp))
		throw well_formed();

	using namespace std::chrono;
	std::unique_ptr<GTimeZone, decltype(&g_time_zone_unref)> utc(g_time_zone_new_utc(), g_time_zone_unref);
	std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(
			g_date_time_new_from_iso8601(text.c_str(), utc.get()), g_date_time_unref);
	if (!date)
		throw well_formed();
	const auto micros = seconds{g_date_time_to_unix(date.get())} +
			microseconds{g_date_time_get_microsecond(date.get())};
	if (micros < ceil<microseconds>(Time::min().time_since_epoch()) ||
			micros > floor<microseconds>(Time::max().time_since_epoch()))
		throw well_formed();
	return Time{duration_cast<Time::duration>(micros)};
}

std::optional<Tree> Attributes(const View& view, const Entry& entry, Time time)
{
	Tree result;
	result.put("tt:RecordingToken", entry.token);
	auto begin = Time::min(), end = Time::max();
	bool any = false;
	for (const auto& [_, config] : entry.tracks)
	{
		const auto coverage = view.Coverage(entry, config);
		const auto covered = std::ranges::find_if(coverage, [&](const auto& span) { return span.Contains(time); });
		if (covered == coverage.end())
		{
			for (const auto& span : coverage)
				if (span.end <= time)
					begin = std::max(begin, span.end);
				else if (span.start > time)
					end = std::min(end, span.start);
			continue;
		}
		const auto selected = std::ranges::find_if(config.history, [&](const auto& interval) {
			const auto available = view.AvailableSpan(entry, interval);
			return available && available->Contains(time);
		});
		if (selected == config.history.end())
			continue;
		const auto& source = *selected->source;
		begin = std::max(begin, covered->start);
		end = std::min(end, covered->end);
		for (const auto& interval : config.history)
		{
			const auto span = view.AvailableSpan(entry, interval);
			if (!span || *interval.source == source)
				continue;
			if (span->end <= time)
				begin = std::max(begin, span->end);
			else if (span->start > time)
				end = std::min(end, span->start);
		}
		any = true;
		auto& track = result.add_child("tt:TrackAttributes", {});
		track.add_child("tt:TrackInformation", TrackInformation(config, coverage));
		if (config.type == "Video")
		{
			const auto video = utility::media::ReadJpegSettings(source.video);
			auto& info = track.add_child("tt:VideoAttributes", {});
			info.put("tt:Width", video.width);
			info.put("tt:Height", video.height);
			info.put("tt:Encoding", utility::media::VideoEncoding);
			info.put("tt:Framerate", video.frameRate);
		}
		else if (config.type == "Audio")
		{
			const auto& format = utility::media::ResolveAudioFormat(*source.audio);
			auto& info = track.add_child("tt:AudioAttributes", {});
			info.put("tt:Bitrate", format.bitrate);
			info.put("tt:Encoding", std::string(format.legacyEncoding));
			info.put("tt:Samplerate", format.sampleRate);
		}
		else
		{
			auto& info = track.add_child("tt:MetadataAttributes", {});
			info.put("tt:CanContainPTZ", false);
			info.put("tt:CanContainAnalytics", false);
			info.put("tt:CanContainNotifications", false);
		}
	}
	if (!any)
		return std::nullopt;
	result.put("tt:From", RecordingUtc(begin));
	result.put("tt:Until", RecordingUtc(end));
	return result;
}

void BindNamespaces(const Tree& node, Namespaces& namespaces)
{
	if (const auto attributes = node.get_child_optional("<xmlattr>"))
		for (const auto& [key, value] : *attributes)
			if (key == "xmlns" || key.starts_with("xmlns:"))
				namespaces[key == "xmlns" ? "" : key.substr(6)] = value.data();
}

std::string NamespaceOf(const std::string& field, const Namespaces& namespaces)
{
	const auto colon = field.find(':');
	const auto found = namespaces.find(colon == std::string::npos ? "" : field.substr(0, colon));
	return found == namespaces.end() ? "" : found->second;
}

using Filter = std::function<bool(const Tree&)>;

// Recording Search 26.06 section 5.22 defines a bounded XPath dialect.
class RecordingFilter
{
public:
	explicit RecordingFilter(const std::string& expression)
	{
		static const std::regex lex(R"re(\s*(//|/|\(|\)|\[|\]|@|,|!=|<=|>=|=|<|>|"[^"]*"|'[^']*'|[A-Za-z_][\w:.-]*))re");
		if (expression.size() > 4096)
			Invalid();
		auto cursor = expression.begin();
		for (std::smatch token; std::regex_search(cursor, expression.end(), token, lex, std::regex_constants::match_continuous);)
		{
			tokens_.push_back(token[1]);
			cursor = token[0].second;
		}
		if (!std::all_of(cursor, expression.end(), [](unsigned char ch) { return std::isspace(ch); }))
			Invalid();
	}

	Filter Parse()
	{
		auto result = Expression(0);
		if (position_ != tokens_.size())
			Invalid();
		return result;
	}

private:
	[[noreturn]] static void Invalid()
	{
		throw metadata::Fault("InvalidFilterFault", "Unsupported recording information filter expression");
	}

	bool Eat(std::string_view token)
	{
		if (position_ == tokens_.size() || tokens_[position_] != token)
			return false;
		++position_;
		return true;
	}

	void Require(std::string_view token)
	{
		if (!Eat(token))
			Invalid();
	}

	std::string Next()
	{
		if (position_ == tokens_.size())
			Invalid();
		return tokens_[position_++];
	}

	std::string Name()
	{
		const auto token = Next();
		if (!std::isalpha(static_cast<unsigned char>(token.front())) && token.front() != '_')
			Invalid();
		return exns::get_element_without_ns(token);
	}

	std::string Literal()
	{
		const auto token = Next();
		if (token.front() != '"' && token.front() != '\'')
			Invalid();
		return token.substr(1, token.size() - 2);
	}

	static bool CheckPath(const Tree& tree, const std::vector<std::string>& path, std::size_t step,
						  bool descendants, const Filter& match)
	{
		for (const auto& [key, child] : tree)
		{
			if (exns::get_element_without_ns(key) == path[step] &&
				(step + 1 == path.size() ? match(child) : CheckPath(child, path, step + 1, false, match)))
				return true;
			if (descendants && CheckPath(child, path, step, true, match))
				return true;
		}
		return false;
	}

	Filter Comparison()
	{
		const bool attr = Eat("@");
		const auto name = Name();
		const auto op = Next();
		if (op != "=" && op != "!=" && op != "<" && op != "<=" && op != ">" && op != ">=")
			Invalid();
		const auto value = Literal();
		return [=](const Tree& node) {
			const auto* parent = &node;
			if (attr)
			{
				const auto attributes = node.get_child_optional("<xmlattr>");
				if (!attributes)
					return false;
				parent = &*attributes;
			}
			return std::ranges::any_of(*parent, [&](const auto& child) {
				if (exns::get_element_without_ns(child.first) != name)
					return false;
				const auto& text = child.second.data();
				if (op == "=") return text == value;
				if (op == "!=") return text != value;
				char* afterText = nullptr;
				char* afterValue = nullptr;
				const auto a = g_ascii_strtod(text.c_str(), &afterText);
				const auto b = g_ascii_strtod(value.c_str(), &afterValue);
				if (afterText == text.c_str() || *afterText || afterValue == value.c_str() || *afterValue)
					return false;
				if (op == "<") return a < b;
				if (op == "<=") return a <= b;
				if (op == ">") return a > b;
				return a >= b;
			});
		};
	}

	Filter Atom(unsigned depth, bool predicate)
	{
		if (depth > 32)
			Invalid();
		const bool negate = Eat("not");
		if (negate || Eat("("))
		{
			if (negate)
				Require("(");
			auto test = Expression(depth + 1, predicate);
			Require(")");
			return [test, negate](const Tree& node) { return test(node) != negate; };
		}
		if (predicate)
			return Comparison();
		const bool contains = Eat("contains");
		if (!contains)
			Require("boolean");
		Require("(");
		const bool descendants = Eat("//");
		if (!descendants)
			Require("/");
		std::vector<std::string> path{Name()};
		while (Eat("/"))
			path.push_back(Name());
		if (!descendants && path.front() == "RecordingInformation" && path.size() > 1)
			path.erase(path.begin());
		Filter match = [](const Tree&) { return true; };
		if (contains)
		{
			Require(",");
			match = [value = Literal()](const Tree& node) { return node.data().find(value) != std::string::npos; };
		}
		else if (Eat("["))
		{
			match = Expression(depth + 1, true);
			Require("]");
		}
		Require(")");
		return [path = std::move(path), descendants, match](const Tree& tree) {
			return CheckPath(tree, path, 0, descendants, match);
		};
	}

	Filter Expression(unsigned depth, bool predicate = false)
	{
		std::vector<std::vector<Filter>> alternatives{{Atom(depth, predicate)}};
		for (;;)
		{
			if (Eat("and"))
				alternatives.back().push_back(Atom(depth, predicate));
			else if (Eat("or"))
				alternatives.push_back({Atom(depth, predicate)});
			else
				break;
		}
		return [alternatives = std::move(alternatives)](const Tree& node) {
			return std::ranges::any_of(alternatives, [&](const auto& terms) {
				return std::ranges::all_of(terms, [&](const auto& term) { return term(node); });
			});
		};
	}

	std::vector<std::string> tokens_;
	std::size_t position_ = 0;
};

struct Scope
{
	std::set<std::string> recordings, sources, receivers;
	std::set<std::string> legacySources;
	bool hasSourceSelectors = false;
	Filter filter = [](const Tree&) { return true; };

	Scope(const Tree& request, const View& view, RecordingArchive& archive,
		  const utility::media::MediaProfilesManager* profiles)
	{
		for (const auto& [field, item] : request)
		{
			const auto name = exns::get_element_without_ns(field);
			if (name == "IncludedRecordings")
				recordings.insert(item.data());
			else if (name == "IncludedSources")
			{
				hasSourceSelectors = true;
				const auto token = exns::find("Token", item);
				if (token == item.not_found())
					throw well_formed();
				const auto type = item.get<std::string>("<xmlattr>.Type", "");
				if (type == "http://www.onvif.org/ver10/schema/Profile")
					sources.insert(token->second.data());
				else if (type == "http://www.onvif.org/ver10/schema/Receiver")
					receivers.insert(token->second.data());
				else if (profiles && type.empty())
					legacySources.insert(token->second.data());
			}
			else if (name == "RecordingInformationFilter")
				filter = RecordingFilter(item.data()).Parse();
		}
		for (const auto& token : recordings)
			if (std::ranges::none_of(view.entries, [&](const auto& entry) { return entry.token == token; }))
				throw metadata::Fault("InvalidToken", "The recording does not exist");
		if (profiles && !sources.empty())
		{
			const auto lock = profiles->Lock();
			for (const auto& token : sources)
			{
				if (std::ranges::any_of(view.entries, [&](const auto& entry) { return ContainsSource(entry, token, false); }))
					continue;
				try
				{
					profiles->GetProfileByToken(token);
				}
				catch (const no_such_profile&)
				{
					throw metadata::Fault("InvalidSource", "The recording source does not exist");
				}
			}
		}
		if (profiles)
			for (const auto& token : receivers)
			{
				if (std::ranges::any_of(view.entries, [&](const auto& entry) { return ContainsSource(entry, token, true); }))
					continue;
				try
				{
					archive.GetReceiver(token);
				}
				catch (const RecordingArchive::Fault&)
				{
					throw metadata::Fault("InvalidSource", "The Receiver source does not exist");
				}
			}
	}

	static bool ContainsSource(const Entry& entry, const std::string& token, bool receiver)
	{
		if ((!receiver && entry.source.profile == token) || std::ranges::any_of(entry.sources, [&](const auto& input) {
			return (input.kind == RecordingArchive::JobSource::Kind::Receiver) == receiver && input.token == token;
		}))
			return true;
		return std::ranges::any_of(entry.tracks, [&](const auto& track) {
			return std::ranges::any_of(track.second.history, [&](const auto& interval) {
				return interval.source->profile == token && interval.source->channel.empty() == receiver;
			});
		});
	}

	bool Selects(const Entry& entry) const
	{
		return (recordings.empty() && !hasSourceSelectors) || recordings.contains(entry.token) ||
			legacySources.contains(entry.source.profile) || legacySources.contains(entry.configuration.videoSource) ||
			std::ranges::any_of(sources, [&](const auto& token) { return ContainsSource(entry, token, false); }) ||
			std::ranges::any_of(receivers, [&](const auto& token) { return ContainsSource(entry, token, true); }) ||
			std::ranges::any_of(entry.tracks, [&](const auto& track) {
				return std::ranges::any_of(track.second.history, [&](const auto& interval) {
					return legacySources.contains(interval.source->profile) ||
						legacySources.contains(interval.source->videoSource);
				});
			});
	}
};

struct EventFilter
{
	std::shared_ptr<const metadata::Settings> topic, content;

	EventFilter(const Tree& source, Namespaces namespaces)
	{
		BindNamespaces(source, namespaces);
		Tree topicFilter, contentFilters;
		auto& topics = topicFilter.add_child("Filters", {});
		auto& contents = contentFilters.add_child("Filters", {});
		for (const auto& [key, value] : source)
		{
			if (key == "<xmlattr>")
				continue;
			auto bindings = namespaces;
			BindNamespaces(value, bindings);
			const auto kind = exns::get_element_without_ns(key);
			if (NamespaceOf(key, bindings) != NotificationNamespace ||
				(kind != "TopicExpression" && kind != "MessageContent") ||
				std::ranges::any_of(value, [](const auto& child) { return child.first != "<xmlattr>"; }))
				throw metadata::Fault("InvalidFilterFault", "Unsupported event filter element");
			Tree filter, aliases;
			filter.put("Kind", kind);
			filter.put("Dialect", value.get<std::string>("<xmlattr>.Dialect", ""));
			filter.put("Expression", value.data());
			for (const auto& [prefix, uri] : bindings)
				aliases.push_back({prefix, Tree(uri)});
			filter.add_child("Namespaces", aliases);
			auto& list = kind == "TopicExpression" ? topics : contents;
			if (!list.empty())
				throw metadata::Fault("InvalidFilterFault", "Provide at most one filter of each kind");
			list.push_back({"", filter});
		}
		try
		{
			topicFilter.put("Events", true);
			contentFilters.put("Events", true);
			topic = metadata::Compile(topicFilter);
			content = metadata::Compile(contentFilters);
		}
		catch (const metadata::Fault& error)
		{
			throw metadata::Fault("InvalidFilterFault", error.what());
		}
	}

	bool Matches(const event::NotificationMessage& message, bool virtualState) const
	{
		static const Namespaces aliases{{"tns1", TopicNamespace}};
		return topic->accepts(message, aliases) && (virtualState || content->accepts(message, aliases));
	}
};

struct ArchiveEvent
{
	std::string recording, track;
	Time time;
	bool value, virtualState;

	event::NotificationMessage Message() const
	{
		event::NotificationMessage message;
		message.utc_time = RecordingUtc(time);
		message.property_operation = virtualState ? "Initialized" : "Changed";
		message.source_item_descriptions.emplace_back("RecordingToken", recording);
		if (track.empty())
		{
			message.topic = "tns1:RecordingHistory/Recording/State";
			message.data_name = "IsRecording";
		}
		else
		{
			message.topic = "tns1:RecordingHistory/Track/State";
			message.source_item_descriptions.emplace_back("Track", track);
			message.data_name = "IsDataPresent";
		}
		message.data_value = value ? "true" : "false";
		return message;
	}

	Tree Xml() const
	{
		const auto message = Message();
		Tree result;
		result.put("tt:RecordingToken", recording);
		result.put("tt:TrackToken", track);
		result.put("tt:Time", message.utc_time);
		result.put_child("tt:Event", event::serialize_notification(message));
		result.put("tt:StartStateEvent", virtualState);
		return result;
	}
};

struct SearchResource : std::runtime_error
{
	using std::runtime_error::runtime_error;
};

struct Session
{
	enum class Kind { Recordings, Events };
	Kind kind = Kind::Recordings;
	std::vector<Tree> recordings;
	std::vector<ArchiveEvent> events;
	std::size_t index = 0;
	Time endpoint;
	Steady::time_point expires;
	Steady::duration lifetime;

	std::size_t Size() const { return kind == Kind::Events ? events.size() : recordings.size(); }
};

class Search
{
public:
	explicit Search(RecordingArchive& archive, const utility::media::MediaProfilesManager& profiles)
		: archive_(archive), profiles_(profiles)
	{
	}

	Tree Execute(const std::string& operation, const Tree& request, const Namespaces& namespaces)
	{
		std::lock_guard lock(mutex_);
		const auto now = Steady::now();
		std::erase_if(sessions_, [&](const auto& item) { return item.second.expires <= now; });
		auto arg = [&](const char* key) {
			const auto value = exns::find(key, request);
			return value == request.not_found() ? std::string{} : value->second.data();
		};
		Tree result;
		if (operation == "GetServiceCapabilities")
			result.put_child("tse:Capabilities", RecordingSearchCapabilities());
		else if (operation == "GetRecordingSummary")
		{
			const auto view = archive_.Read();
			std::optional<Time> first, last;
			for (const auto& entry : view.entries)
			{
				const auto coverage = view.Coverage(entry);
				if (coverage.empty())
					continue;
				const auto begin = coverage.front().start;
				const auto end = coverage.back().end;
				first = std::min(first.value_or(begin), begin);
				last = std::max(last.value_or(end), end);
			}
			result.put("tse:Summary.tt:DataFrom", RecordingUtc(first.value_or(Time{})));
			result.put("tse:Summary.tt:DataUntil", RecordingUtc(last.value_or(Time{})));
			result.put("tse:Summary.tt:NumberRecordings", view.entries.size());
		}
		else if (operation == "GetRecordingInformation")
		{
			const auto view = archive_.Read();
			const auto entry = std::ranges::find(view.entries, arg("RecordingToken"), &Entry::token);
			if (entry == view.entries.end())
				throw metadata::Fault("InvalidToken", "The recording does not exist");
			result.put_child("tse:RecordingInformation", Information(view, *entry, view.Coverage(*entry)));
		}
		else if (operation == "GetMediaAttributes")
			return GetMediaAttributes(request);
		else if (operation == "FindRecordings" || operation == "FindEvents")
		{
			const bool events = operation == "FindEvents";
			if (events)
				Fields(request, namespaces, {"StartPoint", "EndPoint", "Scope", "SearchFilter", "IncludeStartState",
											 "MaxMatches", "KeepAliveTime"});
			if (sessions_.size() >= 256)
				throw SearchResource("Too many recording search sessions");
			const auto scope = exns::find("Scope", request);
			if (scope == request.not_found())
				throw well_formed();
			Session session;
			session.lifetime = KeepAlive(arg("KeepAliveTime"));
			const auto view = archive_.Read();
			const Scope selector(scope->second, view, archive_, events ? nullptr : &profiles_);
			const auto limit = Limit(arg("MaxMatches"), std::numeric_limits<std::size_t>::max());
			if (events)
			{
				const auto filter = exns::find("SearchFilter", request);
				const auto include = arg("IncludeStartState");
				if (filter == request.not_found() || (include != "true" && include != "false" && include != "1" && include != "0"))
					throw well_formed();
				const auto start = AttributeTime(arg("StartPoint"));
				const auto endPoint = arg("EndPoint");
				const auto end = endPoint.empty() ? std::max(start, view.now) : AttributeTime(endPoint);
				const EventFilter eventFilter(filter->second, namespaces);
				session = FindEvents(view, selector, eventFilter, start, end, include == "true" || include == "1", limit,
									 session.lifetime);
			}
			else
			{
				session.endpoint = view.now;
				for (const auto& entry : view.entries)
				{
					if (session.recordings.size() >= limit)
						break;
					if (!selector.Selects(entry))
						continue;
					auto info = Information(view, entry, view.Coverage(entry));
					if (selector.filter(info))
						session.recordings.push_back(std::move(info));
				}
			}
			const auto token = boost::uuids::to_string(boost::uuids::random_generator()());
			session.expires = Steady::now() + session.lifetime;
			sessions_.emplace(token, std::move(session));
			result.put("tse:SearchToken", token);
		}
		else
		{
			const auto found = sessions_.find(arg("SearchToken"));
			if (found == sessions_.end())
				throw metadata::Fault("InvalidToken", "The search session does not exist or has expired");
			auto& session = found->second;
			const bool events = session.kind == Session::Kind::Events;
			if ((operation == "GetEventSearchResults" && !events) || (operation == "GetRecordingSearchResults" && events))
				throw metadata::Fault("InvalidToken", "This search token belongs to a different search operation");
			if (operation == "EndSearch")
			{
				result.put("tse:Endpoint", RecordingUtc(session.endpoint));
				sessions_.erase(found);
			}
			else if (operation == "GetSearchState")
			{
				result.put("tse:State", "Searching");
				session.expires = Steady::now() + session.lifetime;
			}
			else
			{
				Fields(request, namespaces, {"SearchToken", "MinResults", "MaxResults", "WaitTime"});
				// Both search kinds have already collected their matches. A minimum or
				// wait time cannot make more results available to an eager search.
				if (exns::find("MinResults", request) != request.not_found())
					ParseInteger(arg("MinResults"));
				if (exns::find("WaitTime", request) != request.not_found())
					DurationSeconds(arg("WaitTime"));
				const auto size = session.Size();
				const auto limit = Limit(arg("MaxResults"), size);
				const auto end = session.index + std::min(limit, size - session.index);
				Tree list;
				list.put("tt:SearchState", end == size ? "Completed" : "Searching");
				for (auto index = session.index; index < end; ++index)
					if (events)
						list.add_child("tt:Result", session.events[index].Xml());
					else
						list.add_child("tt:RecordingInformation", session.recordings[index]);
				result.put_child("tse:ResultList", list);
				if (end == size)
					sessions_.erase(found);
				else
				{
					session.index = end;
					session.expires = Steady::now() + session.lifetime;
				}
			}
		}
		return result;
	}

private:
	static void Fields(const Tree& request, const Namespaces& bindings, const std::vector<std::string>& order)
	{
		auto next = order.begin();
		for (const auto& [key, node] : request)
		{
			if (key == "<xmlattr>")
				continue;
			auto namespaces = bindings;
			BindNamespaces(node, namespaces);
			next = std::find(next, order.end(), exns::get_element_without_ns(key));
			if (next == order.end() || NamespaceOf(key, namespaces) != RecordingSearchNamespace)
				throw well_formed();
			++next;
		}
	}

	Tree GetMediaAttributes(const Tree& request) const
	{
		std::set<std::string> tokens;
		std::optional<Time> time;
		for (const auto& [key, node] : request)
		{
			if (key == "<xmlattr>")
				continue;
			const auto field = exns::get_element_without_ns(key);
			if (time || (field != "Time" && field != "RecordingTokens"))
				throw well_formed();
			if (field == "Time")
				time = AttributeTime(node.data());
			else
				tokens.insert(node.data());
		}
		if (!time)
			throw well_formed();

		const auto view = archive_.Read();
		for (const auto& token : tokens)
			if (std::ranges::none_of(view.entries, [&](const auto& entry) { return entry.token == token; }))
				throw metadata::Fault("InvalidToken", "The recording does not exist");

		Tree result;
		for (const auto& entry : view.entries)
		{
			if (!tokens.empty() && !tokens.contains(entry.token))
				continue;
			if (auto attributes = Attributes(view, entry, *time))
				result.add_child("tse:MediaAttributes", std::move(*attributes));
		}
		return result;
	}

	static int ParseInteger(std::string text)
	{
		boost::trim(text);
		try
		{
			std::size_t size = 0;
			const auto value = std::stoi(text, &size);
			if (size == text.size())
				return value;
		}
		catch (const std::logic_error&)
		{
		}
		throw well_formed();
	}

	static std::size_t Limit(const std::string& text, std::size_t fallback)
	{
		if (text.empty())
			return fallback;
		const auto limit = ParseInteger(text);
		if (limit < 0)
			throw well_formed();
		return static_cast<std::size_t>(limit);
	}

	static double DurationSeconds(std::string value)
	{
		boost::trim(value);
		const bool negative = value.starts_with('-');
		std::string_view remaining(value);
		remaining.remove_prefix(negative ? 1 : 0);
		if (!remaining.starts_with('P'))
			throw well_formed();
		remaining.remove_prefix(1);
		if (remaining.empty() || remaining.ends_with('T'))
			throw well_formed();

		constexpr std::string_view units = "YMDHMS";
		constexpr double scale[] = {31536000, 2592000, 86400, 3600, 60, 1};
		std::size_t next = 0;
		bool time = false;
		double seconds = 0;
		while (!remaining.empty())
		{
			if (!time && remaining.starts_with('T'))
			{
				time = true;
				next = 3;
				remaining.remove_prefix(1);
			}
			const auto whole = remaining.find_first_not_of("0123456789");
			if (whole == 0 || whole == std::string_view::npos)
				throw well_formed();
			auto length = whole;
			if (remaining[length] == '.')
			{
				const auto digits = remaining.substr(length + 1).find_first_not_of("0123456789");
				if (digits == 0 || digits == std::string_view::npos)
					throw well_formed();
				length += 1 + digits;
			}
			const auto unit = units.find(remaining[length], next);
			if (unit == std::string_view::npos || (unit >= 3) != time || (length != whole && unit != 5))
				throw well_formed();
			seconds += g_ascii_strtod(remaining.data(), nullptr) * scale[unit];
			next = unit + 1;
			remaining.remove_prefix(length + 1);
		}
		return negative ? -seconds : seconds;
	}

	static Steady::duration KeepAlive(const std::string& value)
	{
		const auto duration = DurationSeconds(value);
		if (duration < 0)
			throw well_formed();
		const auto seconds = std::clamp(duration, 0.1, 3600.);
		return std::chrono::duration_cast<Steady::duration>(std::chrono::duration<double>(seconds));
	}

	Session FindEvents(const View& view, const Scope& scope, const EventFilter& filter, Time start, Time end,
					   bool includeState, std::size_t limit, Steady::duration lifetime) const
	{
		const bool reverse = end < start;
		const auto before = [reverse](const ArchiveEvent& a, const ArchiveEvent& b) {
			if (a.time != b.time)
				return reverse ? a.time > b.time : a.time < b.time;
			// Initialized state precedes changes at the same timestamp; stable sort keeps mode changes in order.
			if (a.virtualState != b.virtualState)
				return a.virtualState;
			return std::tie(a.recording, a.track) < std::tie(b.recording, b.track);
		};
		Session session;
		session.kind = Session::Kind::Events;
		session.endpoint = end;
		session.lifetime = lifetime;
		std::size_t budget = 100000;
		for (const auto& [_, active] : sessions_)
			budget -= active.events.size();
		const auto capacity = std::min(limit, budget + 1);
		if (!capacity)
			return session;
		std::size_t ordinal = 0;
		using Match = std::pair<ArchiveEvent, std::size_t>;
		const auto ordered = [&](const Match& a, const Match& b) {
			if (before(a.first, b.first)) return true;
			if (before(b.first, a.first)) return false;
			return a.second < b.second;
		};
		std::vector<Match> matches;
		const auto [lower, upper] = std::minmax(start, end);
		const auto append = [&](ArchiveEvent event) {
			if (event.time < lower || event.time > upper || !filter.Matches(event.Message(), event.virtualState))
				return;
			Match match{std::move(event), ordinal++};
			if (matches.size() == capacity)
			{
				if (!ordered(match, matches.front()))
					return;
				std::pop_heap(matches.begin(), matches.end(), ordered);
				matches.pop_back();
			}
			matches.push_back(std::move(match));
			std::push_heap(matches.begin(), matches.end(), ordered);
		};
		for (const auto& entry : view.entries)
		{
			if (!scope.Selects(entry))
				continue;
			const auto coverage = view.Coverage(entry);
			if (!scope.filter(Information(view, entry, coverage)))
				continue;
			for (const auto& mode : entry.modeHistory)
				append({entry.token, {}, mode.time, mode.active, false});
			std::map<std::string, std::vector<Span>> tracks;
			for (const auto& [token, track] : entry.tracks)
			{
				auto& spans = tracks.emplace(token, view.Coverage(entry, track)).first->second;
				for (const auto& span : spans)
				{
					append({entry.token, token, span.start, true, false});
					if (!span.open)
						append({entry.token, token, span.end, false, false});
				}
			}
			const auto virtualAt = [&](Time point) {
				const auto mode = std::find_if(entry.modeHistory.rbegin(), entry.modeHistory.rend(),
											   [&](const auto& change) { return change.time <= point; });
				append({entry.token, {}, point, mode != entry.modeHistory.rend() && mode->active, true});
				for (const auto& [track, spans] : tracks)
				{
					const auto present = std::ranges::any_of(spans, [&](const auto& span) {
						return span.Contains(point) || (span.open && span.end == point);
					});
					append({entry.token, track, point, present, true});
				}
			};
			if (includeState)
			{
				virtualAt(start);
				if (reverse)
					virtualAt(end);
			}
		}
		if (matches.size() > budget)
			throw SearchResource("Too many event results for the current search sessions");
		std::sort_heap(matches.begin(), matches.end(), ordered);
		session.events.reserve(matches.size());
		for (auto& [event, _] : matches)
			session.events.push_back(std::move(event));
		return session;
	}

	RecordingArchive& archive_;
	const utility::media::MediaProfilesManager& profiles_;
	std::mutex mutex_;
	std::map<std::string, Session> sessions_;
};

struct Handler : OnvifRequestBase
{
	Handler(const std::string& operation, const std::map<std::string, std::string>& ns,
					const std::shared_ptr<Tree>& config, const std::shared_ptr<Search>& search)
		: OnvifRequestBase(operation, operation == "GetServiceCapabilities" ? auth::SECURITY_LEVELS::PRE_AUTH :
																																	auth::SECURITY_LEVELS::READ_MEDIA, ns, config),
			search_(search)
	{
	}
	void operator()(std::shared_ptr<HttpServer::Response> response,
									std::shared_ptr<HttpServer::Request> request) override
	{
		Tree input;
		pt::read_xml(request->content, input);
		auto envelope = utility::soap::getEnvelopeTree(ns_);
		const auto& operation = StreamOperation(input, name());
		Namespaces namespaces;
		const auto& requestEnvelope = exns::find("Envelope", input)->second;
		const auto& body = exns::find("Body", requestEnvelope)->second;
		for (const Tree* node : {&requestEnvelope, &body, &operation})
			BindNamespaces(*node, namespaces);
		if ((name() == "FindEvents" || name() == "GetEventSearchResults") &&
			NamespaceOf(exns::find(name(), body)->first, namespaces) != RecordingSearchNamespace)
			throw well_formed();
		bool resourceError = false;
		try
		{
			envelope.add_child("s:Body.tse:" + name() + "Response", search_->Execute(name(), operation, namespaces));
		}
		catch (const SearchResource& error)
		{
			resourceError = true;
			auto& fault = envelope.add_child("s:Body.s:Fault", {});
			fault.put("s:Code.s:Value", "s:Receiver");
			fault.put("s:Code.s:Subcode.s:Value", "ter:Action");
			fault.put("s:Code.s:Subcode.s:Subcode.s:Value", "ter:ResourceProblem");
			fault.put("s:Reason.s:Text", error.what());
			fault.put("s:Reason.s:Text.<xmlattr>.xml:lang", "en");
		}
		Tree root;
		root.put_child("s:Envelope", envelope);
		std::ostringstream out;
		pt::write_xml(out, root);
		if (resourceError)
			utility::http::fillResponseWithHeaders(*response, out.str(), utility::http::ServerErrorDefaultWriter);
		else
			utility::http::fillResponseWithHeaders(*response, out.str());
	}

	std::shared_ptr<Search> search_;
};
} // namespace

RecordingSearchService::RecordingSearchService(const std::string& uri, const std::string& name,
																							 std::shared_ptr<IOnvifServer> server)
	: IOnvifService(uri, name, server)
{
	auto search = std::make_shared<Search>(*server->GetServerConfigs()->archive, *server->MediaProfilesManager());
	for (const auto* operation : {"GetServiceCapabilities", "GetRecordingSummary", "GetRecordingInformation", "GetMediaAttributes",
								 "FindRecordings", "GetRecordingSearchResults", "FindEvents", "GetEventSearchResults",
								 "GetSearchState", "EndSearch"})
		requestHandlers_.push_back(std::make_shared<Handler>(operation, xml_namespaces_, configs_ptree_, search));
}
} // namespace osrv
