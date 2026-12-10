#include "ptz_service.h"

#include "../Server.h"
#include "../onvif/OnvifRequest.h"
#include "../onvif/PtzController.h"

#include "../utility/ChannelTopology.h"
#include "../utility/HttpHelper.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/PtzInventory.h"
#include "../utility/SoapHelper.h"
#include <format>

#include <boost/property_tree/xml_parser.hpp>

namespace osrv::ptz
{
using namespace utility::soap;

namespace
{
constexpr auto ServiceNamespace = "http://www.onvif.org/ver20/ptz/wsdl";
using Security = auth::SECURITY_LEVELS;

void WriteRange(const Tree& source, Tree& xml)
{
	xml.put("tt:URI", source.get<std::string>("URI"));
	for (const auto* axis : {"XRange", "YRange"})
		if (const auto range = source.get_child_optional(axis))
			for (const auto* bound : {"Min", "Max"})
				xml.put(std::string("tt:") + axis + ".tt:" + bound, range->get<std::string>(bound));
}

Tree WriteSpaces(const Tree& node)
{
	Tree result;
	for (const auto& spec : Spaces)
		for (const auto& [_, space] : node.get_child("SupportedPTZSpaces"))
			if (space.get<std::string>("space") == spec.name)
			{
				Tree range;
				WriteRange(space, range);
				result.add_child(std::string("tt:") + spec.name, range);
			}
	return result;
}

Tree WriteNode(const Tree& node)
{
	Tree result;
	result.put("<xmlattr>.token", node.get<std::string>("token"));
	result.put("<xmlattr>.FixedHomePosition", node.get<bool>("FixedHomePosition"));
	result.put("<xmlattr>.GeoMove", false);
	result.put("tt:Name", node.get<std::string>("Name"));
	result.add_child("tt:SupportedPTZSpaces", WriteSpaces(node));
	result.put("tt:MaximumNumberOfPresets", node.get<int>("MaximumNumberOfPresets"));
	result.put("tt:HomeSupported", node.get<bool>("HomeSupported"));
	const Tree empty;
	for (const auto& [_, command] : node.get_child("AuxiliaryCommands", empty))
		result.add("tt:AuxiliaryCommands", command.data());
	if (const auto count = node.get<int>("MaximumNumberOfPresetTours", 0); count > 0)
	{
		auto& tours = result.put_child("tt:Extension.tt:SupportedPresetTour", {});
		tours.put("tt:MaximumNumberOfPresetTours", count);
		for (const auto* operation : {"Start", "Stop", "Pause"})
			tours.add("tt:PTZPresetTourOperation", operation);
	}
	return result;
}

void ReadVectorAttributes(ArgumentReader input, Tree& out, bool panTilt)
{
	const auto& node = input.Node();
	input.Contents(true);
	input.Finish();
	if (!node.get_child_optional("<xmlattr>.x") || (panTilt && !node.get_child_optional("<xmlattr>.y")))
		throw RequestFault::InvalidArgs;
	for (const auto& [key, value] : node.get_child("<xmlattr>"))
	{
		if (key == "x" || key == "space" || (key == "y" && panTilt))
			out.put(key, value.data());
		else if (key != "xmlns" && !key.starts_with("xmlns:"))
			throw RequestFault::InvalidArgs;
	}
}

Tree ReadLimits(ArgumentReader limits, bool panTilt)
{
	limits.Contents();
	auto range = limits.Required("Range", TypesNamespace);
	limits.Finish();
	range.Contents();
	Tree result;
	result.put("URI", range.Required("URI", TypesNamespace).Text());
	for (const auto* name : {"XRange", "YRange"})
	{
		if (std::string_view(name) == "YRange" && !panTilt)
			break;
		auto axis = range.Required(name, TypesNamespace);
		axis.Contents();
		result.put(std::string(name) + ".Min", axis.Required("Min", TypesNamespace).Text());
		result.put(std::string(name) + ".Max", axis.Required("Max", TypesNamespace).Text());
		axis.Finish();
	}
	range.Finish();
	return result;
}

struct Fault
{
	std::string_view detail;
	std::string reason;
	bool receiver = false;
	std::string_view subcode = "ter:InvalidArgVal";
};

bool Boolean(const std::string& value)
{
	if (value == "true" || value == "1")
		return true;
	if (value == "false" || value == "0")
		return false;
	throw RequestFault::InvalidArgs;
}

AxisValues ReadVector(ArgumentReader input, const Tree& node, Space category, std::string_view fault)
{
	input.Contents();
	AxisValues result;
	for (const auto* group : {"PanTilt", "Zoom"})
	{
		const bool panTilt = std::string_view(group) == "PanTilt";
		auto vector = input.Optional(group, TypesNamespace);
		if (!vector)
			continue;
		Tree values;
		ReadVectorAttributes(*vector, values, panTilt);
		const auto& space = NodeSpace(node, static_cast<Space>(category + (panTilt ? 0 : 1)));
		const auto uri = space.get<std::string>("URI");
		if (values.get<std::string>("space", uri) != uri)
			throw Fault{"ter:SpaceNotSupported", "The requested PTZ space is unavailable"};
		const auto read = [&](const char* axis, const char* range) {
			const auto value = values.get_optional<double>(axis);
			if (!value || !ReadRange(space.get_child(range)).Contains(*value))
				throw Fault{fault, "The PTZ coordinate is outside its supported range"};
			return *value;
		};
		if (panTilt)
		{
			result[0] = read("x", "XRange");
			result[1] = read("y", category == SpeedPanTilt ? "XRange" : "YRange");
		}
		else
			result[2] = read("x", "XRange");
	}
	input.Finish();
	return result;
}

Coordinates ReadSpeed(ArgumentReader& args, const Tree& config, const Tree& node)
{
	Coordinates speed{config.get<double>("DefaultPTZSpeed.PanTilt.x"), config.get<double>("DefaultPTZSpeed.PanTilt.y"),
										config.get<double>("DefaultPTZSpeed.Zoom.x")};
	if (auto input = args.Optional("Speed", ServiceNamespace))
	{
		const auto requested = ReadVector(*input, node, SpeedPanTilt, "ter:InvalidSpeed");
		for (std::size_t i = 0; i < speed.size(); ++i)
			speed[i] = requested[i].value_or(speed[i]);
	}
	return speed;
}

Limits ConfigurationLimits(const Tree& config)
{
	return {ReadRange(config.get_child("PanTiltLimits.Range.XRange")),
					ReadRange(config.get_child("PanTiltLimits.Range.YRange")),
					ReadRange(config.get_child("ZoomLimits.Range.XRange"))};
}

Tree WritePosition(const Coordinates& position)
{
	Tree result;
	result.put("tt:PanTilt.<xmlattr>.x", position[0]);
	result.put("tt:PanTilt.<xmlattr>.y", position[1]);
	result.put("tt:PanTilt.<xmlattr>.space", Spaces[AbsolutePanTilt].uri);
	result.put("tt:Zoom.<xmlattr>.x", position[2]);
	result.put("tt:Zoom.<xmlattr>.space", Spaces[AbsoluteZoom].uri);
	return result;
}

Tree WriteAxes(const AxisValues& values, Space category)
{
	Tree result;
	if (values[0])
	{
		result.put("tt:PanTilt.<xmlattr>.x", *values[0]);
		result.put("tt:PanTilt.<xmlattr>.y", *values[1]);
		result.put("tt:PanTilt.<xmlattr>.space", Spaces[category].uri);
	}
	if (values[2])
	{
		result.put("tt:Zoom.<xmlattr>.x", *values[2]);
		result.put("tt:Zoom.<xmlattr>.space", Spaces[category + 1].uri);
	}
	return result;
}

std::string Duration(double seconds)
{
	auto value = std::format("{:.9f}", seconds);
	value.erase(value.find_last_not_of('0') + 1);
	if (value.ends_with('.'))
		value.pop_back();
	return "PT" + value + "S";
}

Tree WriteSpot(const TourSpot& spot)
{
	Tree result;
	if (spot.preset)
		result.put("tt:PresetDetail.tt:PresetToken", *spot.preset);
	else if (spot.home)
		result.put("tt:PresetDetail.tt:Home", true);
	else
		result.put_child("tt:PresetDetail.tt:PTZPosition", WriteAxes(spot.position, AbsolutePanTilt));
	if (auto speed = WriteAxes(spot.speed, SpeedPanTilt); !speed.empty())
		result.put_child("tt:Speed", speed);
	if (spot.stay)
		result.put("tt:StayTime", Duration(*spot.stay));
	return result;
}

Tour ReadTour(ArgumentReader input, const std::string& profile, const Tree& node)
{
	input.Contents(true);
	Tour tour;
	tour.token = input.Node().get<std::string>("<xmlattr>.token", "");
	tour.profile = profile;
	if (auto name = input.Optional("Name", TypesNamespace))
		tour.name = name->Text(64);
	input.Required("Status", TypesNamespace);
	tour.automatic = Boolean(input.Required("AutoStart", TypesNamespace).Text());
	auto starting = input.Required("StartingCondition", TypesNamespace);
	starting.Contents(true);
	if (auto random = starting.Node().get_optional<std::string>("<xmlattr>.RandomPresetOrder");
			random && Boolean(*random))
		throw Fault{"ter:InvalidPresetTour", "Random order is unavailable"};
	if (auto count = starting.Optional("RecurringTime", TypesNamespace))
	{
		count->Text();
		const auto value = count->Node().get_value_optional<int>();
		if (!value)
			throw Fault{"ter:InvalidPresetTour", "Invalid recurrence count"};
		tour.repeats = *value;
	}
	if (auto duration = starting.Optional("RecurringDuration", TypesNamespace))
		tour.duration = Seconds(duration->Text());
	if (auto direction = starting.Optional("Direction", TypesNamespace))
	{
		const auto value = direction->Text();
		if (value != "Forward" && value != "Backward")
			throw Fault{"ter:InvalidPresetTour", "Invalid tour direction"};
		tour.backward = value == "Backward";
	}
	starting.Finish();
	while (auto inputSpot = input.Optional("TourSpot", TypesNamespace))
	{
		if (tour.spots.size() >= MaxTourSpots)
			throw Fault{"ter:TooManyPresets", "The tour has too many spots"};
		inputSpot->Contents();
		TourSpot spot;
		auto detail = inputSpot->Required("PresetDetail", TypesNamespace);
		detail.Contents();
		if (auto token = detail.Optional("PresetToken", TypesNamespace))
			spot.preset = token->Text(64);
		else if (auto home = detail.Optional("Home", TypesNamespace))
		{
			if (!Boolean(home->Text()))
				throw Fault{"ter:InvalidPresetTour", "A home spot requires Home=true"};
			spot.home = true;
		}
		else
			spot.position =
					ReadVector(detail.Required("PTZPosition", TypesNamespace), node, AbsolutePanTilt, "ter:InvalidPresetTour");
		detail.Finish();
		if (auto speed = inputSpot->Optional("Speed", TypesNamespace))
			spot.speed = ReadVector(*speed, node, SpeedPanTilt, "ter:InvalidPresetTour");
		if (auto stay = inputSpot->Optional("StayTime", TypesNamespace))
			spot.stay = Seconds(stay->Text());
		inputSpot->Finish();
		tour.spots.push_back(spot);
	}
	input.Finish();
	return tour;
}

class Handler : public OnvifRequestBase
{
public:
	Handler(const std::string& name, Security security, const std::map<std::string, std::string>& ns,
					const std::shared_ptr<Tree>& configs, utility::media::MediaProfilesManager& manager, Controller& controller)
			: OnvifRequestBase(name, security, ns, configs), manager_(manager), controller_(controller)
	{
	}

	OVERLOAD_REQUEST_HANDLER
	{
		Tree document;
		std::istringstream input(request->content.string());
		pt::read_xml(input, document, pt::xml_parser::no_comments);
		auto envelope = getEnvelopeTree(ns_);
		auto& body = envelope.put_child("s:Body", {});
		bool failed = true, receiver = false;
		try
		{
			const auto operation = ReadOperation(document, name(), ServiceNamespace);
			const auto type = request->header.find("Content-Type");
			const auto contentType = type == request->header.end() ? std::string_view{} : std::string_view(type->second);
			if (!CheckAction(operation, contentType, std::string(ServiceNamespace) + "/" + name()))
				throw RequestFault::TagMismatch;
			ArgumentReader args(operation);
			body.add_child("tptz:" + name() + "Response", Run(args));
			failed = false;
		}
		catch (RequestFault fault)
		{
			AddRequestFault(body, fault);
		}
		catch (const ControlFault& fault)
		{
			receiver = fault.receiver;
			AddFault(body, receiver ? "s:Receiver" : "s:Sender", fault.subcode, fault.detail, fault.what());
		}
		catch (const Fault& fault)
		{
			receiver = fault.receiver;
			AddFault(body, receiver ? "s:Receiver" : "s:Sender", fault.subcode, fault.detail, fault.reason);
		}

		Tree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(),
																					 receiver ? utility::http::ServerErrorDefaultWriter
																					 : failed ? utility::http::ClientErrorDefaultWriter
																										: utility::http::NoErrorDefaultWriter);
	}

private:
	Tree Run(ArgumentReader& args)
	{
		args.Contents();
		const Tree empty;
		const auto& nodes = service_configs_->get_child("Nodes");
		const auto& catalog = manager_.ReaderWriter()->ConfigsTree();
		const auto& configs = catalog.get_child("PTZ", empty);
		Tree result;
		if (name() == "GetServiceCapabilities")
			result.add_child("tptz:Capabilities", Capabilities());
		else if (name() == "GetNodes")
			for (const auto& [_, node] : nodes)
				result.add_child("tptz:PTZNode", WriteNode(node));
		else if (name() == "GetNode")
		{
			const auto token = args.Required("NodeToken", ServiceNamespace).Text(64);
			try
			{
				result.add_child("tptz:PTZNode", WriteNode(ByToken(nodes, token)));
			}
			catch (const std::invalid_argument&)
			{
				throw Fault{"ter:NoEntity", "No such PTZ node"};
			}
		}
		else if (name() == "GetConfigurations")
			for (const auto& [_, config] : configs)
				AddConfiguration(result, config);
		else if (name() == "GetCompatibleConfigurations")
		{
			const auto token = args.Required("ProfileToken", ServiceNamespace).Text(64);
			const auto& profile = manager_.GetProfileByToken(token);
			for (const auto& [_, config] : configs)
				if (manager_.Compatible(profile, "PTZ", config.get<std::string>("token")))
					AddConfiguration(result, config);
		}
		else if (name() == "GetConfiguration")
		{
			const auto token = args.Required("PTZConfigurationToken", ServiceNamespace).Text(64);
			AddConfiguration(result, manager_.GetConfigByToken(token, "PTZ"));
		}
		else if (name() == "GetConfigurationOptions")
		{
			const auto token = args.Required("ConfigurationToken", ServiceNamespace).Text(64);
			const auto& config = manager_.GetConfigByToken(token, "PTZ");
			const auto& node = ByToken(nodes, config.get<std::string>("NodeToken"));
			const auto& options = ByToken(catalog.get_child("PTZConfigurationOptions"), token);
			auto& output = result.add_child("tptz:PTZConfigurationOptions", {});
			output.add_child("tt:Spaces", WriteSpaces(node));
			output.put("tt:PTZTimeout.tt:Min", options.get<std::string>("PTZTimeout.Min"));
			output.put("tt:PTZTimeout.tt:Max", options.get<std::string>("PTZTimeout.Max"));
		}
		else if (name() == "SetConfiguration")
			SetConfiguration(args, nodes);
		else
			result = Control(args, nodes, catalog);
		args.Finish();
		return result;
	}

	Tree Control(ArgumentReader& args, const Tree& nodes, const Tree& catalog)
	{
		const auto profileToken = args.Required("ProfileToken", ServiceNamespace).Text(64);
		const auto& profile = manager_.GetProfileByToken(profileToken);
		const auto token = profile.get<std::string>("PTZ", "");
		if (token.empty() || !manager_.Compatible(profile, "PTZ", token))
			throw Fault{"ter:NoPTZProfile", "The requested profile has no compatible PTZ configuration"};
		auto config = manager_.GetConfigByToken(token, "PTZ");
		const auto nodeToken = config.get<std::string>("NodeToken");
		const auto& node = ByToken(nodes, nodeToken);
		const auto& options = ByToken(catalog.get_child("PTZConfigurationOptions"), token);
		NormalizeConfiguration(config, node, options);

		if (name() == "SendAuxiliaryCommand")
		{
			const auto command = args.Required("AuxiliaryData", ServiceNamespace).Text(128);
			args.Finish();
			Tree result;
			result.put("tptz:AuxiliaryResponse", controller_.Auxiliary(nodeToken, command, profileToken));
			return result;
		}

		if (name().find("PresetTour") != std::string::npos)
			return HandleTours(args, node, config, profileToken, nodeToken);

		if (name() == "GetStatus")
		{
			args.Finish();
			const auto sample = controller_.Read(nodeToken);
			Tree result;
			auto& status = result.add_child("tptz:PTZStatus", {});
			status.put_child("tt:Position", WritePosition(sample.position));
			status.put("tt:MoveStatus.tt:PanTilt", sample.PanTiltMoving() ? "MOVING" : "IDLE");
			status.put("tt:MoveStatus.tt:Zoom", sample.ZoomMoving() ? "MOVING" : "IDLE");
			status.put("tt:UtcTime", std::format("{:%FT%T}Z", std::chrono::floor<std::chrono::milliseconds>(sample.utc)));
			return result;
		}

		if (name() == "Stop")
		{
			const auto panTilt = args.Optional("PanTilt", ServiceNamespace);
			const auto zoom = args.Optional("Zoom", ServiceNamespace);
			const auto stopPanTilt = !panTilt || Boolean(panTilt->Text());
			const auto stopZoom = !zoom || Boolean(zoom->Text());
			args.Finish();
			controller_.Stop(nodeToken, stopPanTilt, stopZoom);
			return {};
		}

		if (name() == "GetPresets")
		{
			args.Finish();
			Tree result;
			for (const auto& [key, preset] : controller_.Presets(nodeToken))
			{
				auto& item = result.add_child("tptz:Preset", {});
				item.put("<xmlattr>.token", key);
				if (!preset.name.empty())
					item.put("tt:Name", preset.name);
				item.put_child("tt:PTZPosition", WritePosition(preset.position));
			}
			return result;
		}
		if (name() == "SetPreset")
		{
			const auto alias = args.Optional("PresetName", ServiceNamespace);
			const auto key = args.Optional("PresetToken", ServiceNamespace);
			args.Finish();
			Tree result;
			result.put("tptz:PresetToken", controller_.SetPreset(nodeToken, key ? std::optional(key->Text(64)) : std::nullopt,
																													 alias ? std::optional(alias->Text(64)) : std::nullopt));
			return result;
		}
		if (name() == "RemovePreset")
		{
			const auto key = args.Required("PresetToken", ServiceNamespace).Text(64);
			args.Finish();
			controller_.RemovePreset(nodeToken, key);
			return {};
		}
		if (name() == "SetHomePosition")
		{
			args.Finish();
			controller_.SetHome(nodeToken);
			return {};
		}
		if (name() == "GotoPreset" || name() == "GotoHomePosition")
		{
			std::optional<std::string> key;
			if (name() == "GotoPreset")
				key = args.Required("PresetToken", ServiceNamespace).Text(64);
			Move move{Motion::Absolute, {}, ReadSpeed(args, config, node), ConfigurationLimits(config)};
			args.Finish();
			controller_.Recall(nodeToken, key, move, profileToken);
			return {};
		}

		const auto absolute = name() == "AbsoluteMove";
		const auto relative = name() == "RelativeMove";
		Move move{absolute	 ? Motion::Absolute
							: relative ? Motion::Relative
												 : Motion::Continuous,
							{},
							{},
							ConfigurationLimits(config)};
		if (move.kind == Motion::Continuous)
		{
			move.values =
					ReadVector(args.Required("Velocity", ServiceNamespace), node, VelocityPanTilt, "ter:InvalidVelocity");
			const auto timeout = args.Optional("Timeout", ServiceNamespace);
			try
			{
				move.timeout = Seconds(timeout ? timeout->Text() : config.get<std::string>("DefaultPTZTimeout"));
				const Range range{Seconds(options.get<std::string>("PTZTimeout.Min")),
													Seconds(options.get<std::string>("PTZTimeout.Max"))};
				if (!range.Contains(move.timeout))
					throw std::invalid_argument("timeout range");
			}
			catch (const std::exception&)
			{
				throw Fault{"ter:TimeoutNotSupported", "The timeout is outside the supported range"};
			}
		}
		else
		{
			move.values = ReadVector(args.Required(absolute ? "Position" : "Translation", ServiceNamespace), node,
															 absolute ? AbsolutePanTilt : RelativePanTilt,
															 absolute ? "ter:InvalidPosition" : "ter:InvalidTranslation");
			move.speed = ReadSpeed(args, config, node);
			if (absolute)
				for (std::size_t i = 0; i < move.values.size(); ++i)
					if (move.values[i] && !move.limits[i].Contains(*move.values[i]))
						throw Fault{"ter:InvalidPosition", "The target is outside the PTZ configuration limits"};
		}
		args.Finish();
		controller_.Command(nodeToken, move);
		return {};
	}

	Tree HandleTours(ArgumentReader& args, const Tree& node, const Tree& config, const std::string& profile,
									 const std::string& nodeToken)
	{
		Tree result;
		if (name() == "GetPresetTours")
		{
			args.Finish();
			for (const auto& tour : controller_.Tours(nodeToken, profile))
				result.add_child("tptz:PresetTour", WriteTour(tour));
		}
		else if (name() == "CreatePresetTour")
		{
			args.Finish();
			result.put("tptz:PresetTourToken", controller_.CreateTour(nodeToken, profile));
		}
		else if (name() == "ModifyPresetTour")
		{
			auto input = args.Required("PresetTour", ServiceNamespace);
			args.Finish();
			Tour tour;
			try
			{
				tour = ReadTour(input, profile, node);
			}
			catch (const std::exception&)
			{
				throw Fault{"ter:InvalidPresetTour", "Invalid preset tour parameters"};
			}
			controller_.ModifyTour(nodeToken, std::move(tour));
		}
		else if (name() == "GetPresetTourOptions")
		{
			const auto key = args.Optional("PresetTourToken", ServiceNamespace);
			args.Finish();
			if (key)
				controller_.GetTour(nodeToken, profile, key->Text(64));
			auto& options = result.put_child("tptz:Options", {});
			options.put("tt:AutoStart", true);
			auto& starting = options.put_child("tt:StartingCondition", {});
			starting.put("tt:RecurringTime.tt:Min", 1);
			starting.put("tt:RecurringTime.tt:Max", MaxTourRepeats);
			starting.put("tt:RecurringDuration.tt:Min", "PT0.001S");
			starting.put("tt:RecurringDuration.tt:Max", Duration(MaxTourDuration));
			starting.add("tt:Direction", "Forward");
			starting.add("tt:Direction", "Backward");
			auto& spot = options.put_child("tt:TourSpot", {});
			auto& detail = spot.put_child("tt:PresetDetail", {});
			for (const auto& [token, preset] : controller_.Presets(nodeToken))
				detail.add("tt:PresetToken", token);
			detail.put("tt:Home", controller_.HasHome(nodeToken));
			WriteRange(config.get_child("PanTiltLimits.Range"), detail.put_child("tt:PanTiltPositionSpace", {}));
			WriteRange(config.get_child("ZoomLimits.Range"), detail.put_child("tt:ZoomPositionSpace", {}));
			spot.put("tt:StayTime.tt:Min", "PT0S");
			spot.put("tt:StayTime.tt:Max", Duration(MaxSpotStay));
		}
		else
		{
			const auto key = args.Required("PresetTourToken", ServiceNamespace).Text(64);
			if (name() == "OperatePresetTour")
			{
				const auto operation = args.Required("Operation", ServiceNamespace).Text();
				args.Finish();
				controller_.OperateTour(nodeToken, profile, key, operation);
			}
			else
			{
				args.Finish();
				if (name() == "GetPresetTour")
					result.put_child("tptz:PresetTour", WriteTour(controller_.GetTour(nodeToken, profile, key)));
				else
					controller_.RemoveTour(nodeToken, profile, key);
			}
		}
		return result;
	}

	void AddConfiguration(Tree& list, const Tree& config)
	{
		Tree xml;
		fillPtzConfig(config, xml, manager_);
		list.add_child("tptz:PTZConfiguration", xml);
	}

	void SetConfiguration(ArgumentReader& args, const Tree& nodes)
	{
		auto input = args.Required("PTZConfiguration", ServiceNamespace);
		input.Contents(true);
		const auto token = input.Node().get<std::string>("<xmlattr>.token", "");
		const auto& stored = manager_.GetConfigByToken(token, "PTZ");
		auto candidate = stored;
		candidate.put("Name", input.Required("Name", TypesNamespace).Text(64));
		const auto useCount = input.Required("UseCount", TypesNamespace);
		useCount.Text();
		if (!useCount.Node().get_value_optional<int>())
			throw RequestFault::InvalidArgs;
		const auto nodeToken = input.Required("NodeToken", TypesNamespace).Text(64);
		if (nodeToken != stored.get<std::string>("NodeToken"))
			throw Fault{"ter:ConfigModify", "NodeToken is assigned by the server"};
		for (const auto& spec : Spaces)
			if (spec.defaultField)
				if (auto space = input.Optional(spec.defaultField, TypesNamespace))
					candidate.put(spec.defaultField, space->Text());
		if (auto speed = input.Optional("DefaultPTZSpeed", TypesNamespace))
		{
			speed->Contents();
			if (auto panTilt = speed->Optional("PanTilt", TypesNamespace))
				ReadVectorAttributes(*panTilt, candidate.put_child("DefaultPTZSpeed.PanTilt", {}), true);
			if (auto zoom = speed->Optional("Zoom", TypesNamespace))
				ReadVectorAttributes(*zoom, candidate.put_child("DefaultPTZSpeed.Zoom", {}), false);
			speed->Finish();
		}
		if (auto timeout = input.Optional("DefaultPTZTimeout", TypesNamespace))
			candidate.put("DefaultPTZTimeout", timeout->Text());
		if (auto limits = input.Optional("PanTiltLimits", TypesNamespace))
			candidate.put_child("PanTiltLimits.Range", ReadLimits(*limits, true));
		if (auto limits = input.Optional("ZoomLimits", TypesNamespace))
			candidate.put_child("ZoomLimits.Range", ReadLimits(*limits, false));
		input.Finish();
		Boolean(args.Required("ForcePersistence", ServiceNamespace).Text());
		args.Finish();
		auto* writer = manager_.ReaderWriter();
		auto& catalog = writer->ConfigsTree();
		try
		{
			NormalizeConfiguration(candidate, ByToken(nodes, nodeToken),
														 ByToken(catalog.get_child("PTZConfigurationOptions"), token));
		}
		catch (const std::exception& error)
		{
			throw Fault{"ter:ConfigModify", error.what()};
		}
		controller_.CheckConfiguration(token, ConfigurationLimits(candidate));
		auto& config = const_cast<Tree&>(stored);
		config.swap(candidate);
		try
		{
			writer->Save(false);
		}
		catch (...)
		{
			config.swap(candidate);
			throw Fault{"ter:ConfigurationConflict", "The PTZ configuration could not be saved", true, "ter:Action"};
		}
		UpdateRoutes(manager_, controller_, nodes);
	}

	utility::media::MediaProfilesManager& manager_;
	Controller& controller_;
};
} // namespace

Tree WriteTour(const TourStatus& tour)
{
	const auto& definition = tour.definition;
	Tree result;
	result.put("<xmlattr>.token", definition.token);
	if (!definition.name.empty())
		result.put("tt:Name", definition.name);
	auto& status = result.put_child("tt:Status", {});
	status.put("tt:State", std::string(tour.state));
	if (tour.current)
		status.put_child("tt:CurrentTourSpot", WriteSpot(definition.spots.at(*tour.current)));
	result.put("tt:AutoStart", definition.automatic);
	auto& starting = result.put_child("tt:StartingCondition", {});
	if (definition.repeats)
		starting.put("tt:RecurringTime", *definition.repeats);
	if (definition.duration)
		starting.put("tt:RecurringDuration", Duration(*definition.duration));
	starting.put("tt:Direction", definition.backward ? "Backward" : "Forward");
	for (const auto& spot : definition.spots)
		result.add_child("tt:TourSpot", WriteSpot(spot));
	return result;
}

void UpdateRoutes(const utility::media::MediaProfilesManager& manager, Controller& controller, const Tree& nodes)
{
	const auto lock = manager.Lock();
	const auto& catalog = manager.ReaderWriter()->ConfigsTree();
	std::map<std::string, Route> routes;
	for (const auto& [_, profile] : catalog.get_child("MediaProfiles"))
	{
		const auto token = profile.get<std::string>("PTZ", "");
		if (token.empty() || !manager.Compatible(profile, "PTZ", token))
			continue;
		auto config = manager.GetConfigByToken(token, "PTZ");
		const auto nodeToken = config.get<std::string>("NodeToken");
		const auto& options = ByToken(catalog.get_child("PTZConfigurationOptions"), token);
		NormalizeConfiguration(config, ByToken(nodes, nodeToken), options);
		const auto video = profile.get<std::string>("VideoSource", "");
		const auto source =
				video.empty() ? std::string{} : manager.GetConfigByToken(video, "VideoSource").get<std::string>("SourceToken");
		routes.emplace(profile.get<std::string>("token"), Route{nodeToken,
																														token,
																														source,
																														ConfigurationLimits(config),
																														{config.get<double>("DefaultPTZSpeed.PanTilt.x"),
																														 config.get<double>("DefaultPTZSpeed.PanTilt.y"),
																														 config.get<double>("DefaultPTZSpeed.Zoom.x")}});
	}
	controller.Routes(std::move(routes));
}

Tree Capabilities()
{
	Tree result;
	result.put("<xmlattr>.EFlip", false);
	result.put("<xmlattr>.Reverse", false);
	result.put("<xmlattr>.GetCompatibleConfigurations", true);
	result.put("<xmlattr>.MoveStatus", true);
	result.put("<xmlattr>.StatusPosition", true);
	return result;
}

void fillPtzConfig(const Tree& config, Tree& xml, const utility::media::MediaProfilesManager& manager)
{
	const auto token = config.get<std::string>("token");
	xml.put("<xmlattr>.token", token);
	xml.put("tt:Name", config.get<std::string>("Name"));
	xml.put("tt:UseCount", manager.GetUseCount(token, "PTZ"));
	xml.put("tt:NodeToken", config.get<std::string>("NodeToken"));
	for (const auto& spec : Spaces)
		if (spec.defaultField)
			xml.put(std::string("tt:") + spec.defaultField, config.get<std::string>(spec.defaultField, spec.uri));
	for (const auto* group : {"PanTilt", "Zoom"})
	{
		const auto path = std::string("DefaultPTZSpeed.") + group;
		if (const auto speed = config.get_child_optional(path))
			for (const auto& [key, value] : *speed)
				xml.put(std::string("tt:DefaultPTZSpeed.tt:") + group + ".<xmlattr>." + key, value.data());
	}
	xml.put("tt:DefaultPTZTimeout", config.get<std::string>("DefaultPTZTimeout"));
	for (const auto* group : {"PanTiltLimits", "ZoomLimits"})
		if (const auto range = config.get_child_optional(std::string(group) + ".Range"))
			WriteRange(*range, xml.put_child(std::string("tt:") + group + ".tt:Range", {}));
}

} // namespace osrv::ptz

namespace osrv
{
PTZService::PTZService(const std::string& service_uri, const std::string& service_name,
											 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)
{
	auto& manager = *srv->MediaProfilesManager();
	auto lock = manager.Lock();
	auto& catalog = manager.ReaderWriter()->ConfigsTree();
	auto& nodes = configs_ptree_->get_child("Nodes");
	ptz::NormalizeNodes(nodes, catalog, manager.Topology());
	if (!catalog.get_child_optional("PTZ"))
		catalog.put_child("PTZ", {});
	for (auto& [_, config] : catalog.get_child("PTZ"))
		ptz::NormalizeConfiguration(
				config, ptz::ByToken(nodes, config.get<std::string>("NodeToken")),
				ptz::ByToken(catalog.get_child("PTZConfigurationOptions"), config.get<std::string>("token")));

	if (const auto* topology = manager.Topology())
		for (auto& [_, node] : nodes)
			node.put("channel", std::string(topology->Owner("PTZNodes", node.get<std::string>("token"))));
	server_configs_->ptz_controller = std::make_shared<ptz::Controller>(
			nodes, ptz::Controller::Clock::now, true, srv->ConfigsPath() + "/ptz_state.json",
			[logger = log_](const std::string& error) { logger->Error("Cannot load or checkpoint PTZ state: " + error); });
	auto& controller = *server_configs_->ptz_controller;
	ptz::UpdateRoutes(manager, controller, nodes);

	using Level = auth::SECURITY_LEVELS;
	for (const auto* operation : {"GetNodes", "GetNode", "GetConfiguration", "GetConfigurations",
																"GetConfigurationOptions", "GetCompatibleConfigurations", "GetStatus", "GetPresets",
																"GetPresetTours", "GetPresetTour", "GetPresetTourOptions"})
		requestHandlers_.push_back(std::make_shared<ptz::Handler>(operation, Level::READ_MEDIA, xml_namespaces_,
																															configs_ptree_, manager, controller));
	requestHandlers_.push_back(std::make_shared<ptz::Handler>("GetServiceCapabilities", Level::PRE_AUTH, xml_namespaces_,
																														configs_ptree_, manager, controller));
	for (const auto* operation :
			 {"SetConfiguration", "AbsoluteMove", "RelativeMove", "ContinuousMove", "Stop", "SetPreset", "GotoPreset",
				"RemovePreset", "SetHomePosition", "GotoHomePosition", "CreatePresetTour", "ModifyPresetTour",
				"OperatePresetTour", "RemovePresetTour", "SendAuxiliaryCommand"})
		requestHandlers_.push_back(std::make_shared<ptz::Handler>(operation, Level::ACTUATE, xml_namespaces_,
																															configs_ptree_, manager, controller));
}
} // namespace osrv
