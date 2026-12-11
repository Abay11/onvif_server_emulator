#include "deviceio_service.h"

#include "IOnvifServer.h"

#include "../onvif/OnvifRequest.h"
#include "../Server.h"
#include "../utility/ChannelTopology.h"
#include "../utility/DeviceIo.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/HttpHelper.h"
#include "../utility/SoapHelper.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <glib.h>
#include <regex>

// List of implemented methods
const std::string GetVideoSources{"GetVideoSources"};
const std::string GetAudioSources{"GetAudioSources"};
const std::string GetAudioOutputs{"GetAudioOutputs"};

namespace pt = boost::property_tree;

namespace osrv
{
pt::ptree DeviceIOCapabilities(IOnvifServer& server)
{
	const auto& manager = *server.MediaProfilesManager();
	const auto& catalog = manager.ReaderWriter()->ConfigsTree();
	const pt::ptree empty;
	pt::ptree attributes;
	attributes.put("AudioOutputs", manager.AudioOutputs().size());
	attributes.put("AudioSources", catalog.get_child("AudioSources", empty).size());
	if (const auto* topology = manager.Topology())
		attributes.put("VideoSources", topology->Channels().size());
	const auto configs = server.GetServerConfigs();
	const auto state = configs && configs->device_io ? configs->device_io->GetSnapshot() : nullptr;
	attributes.put("DigitalInputs", state ? state->inputs.size() : 0);
	attributes.put("RelayOutputs", state ? state->relays.size() : 0);
	attributes.put("DigitalInputOptions", true);
	pt::ptree result;
	result.put_child("<xmlattr>", std::move(attributes));
	return result;
}

struct DeviceIOHandler : public OnvifRequestBase
{
private:
	const std::shared_ptr<IOnvifServer> onvif_srv_;

public:
	DeviceIOHandler(const std::map<std::string, std::string>& xs, const std::shared_ptr<pt::ptree>& serviceConfigs,
											 const std::shared_ptr<IOnvifServer>& srv, const std::string& operation)
			: OnvifRequestBase(operation, auth::SECURITY_LEVELS::READ_MEDIA, xs, serviceConfigs), onvif_srv_(srv)
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto envelope_tree = utility::soap::getEnvelopeTree(ns_);
		pt::ptree response_node;

		const auto& manager = *onvif_srv_->MediaProfilesManager();
		if (name() == GetAudioOutputs)
		{
			for (const auto& [_, audio] : manager.AudioOutputs())
				response_node.add("tmd:Token", audio.get<std::string>("token"));
		}
		else if (name() == GetAudioSources)
		{
			for (const auto& [_, audio] : manager.ReaderWriter()->ConfigsTree().get_child("AudioSources"))
				response_node.add("tmd:Token", audio.get<std::string>("Token"));
		}
		else if (const auto* topology = manager.Topology())
		{
			for (const auto& [_, channel] : topology->Channels())
				response_node.add("tmd:Token", channel.get<std::string>("videoSource.token"));
		}
		else
		{
			auto media_config = onvif_srv_->MediaService()->Configs();
			for (const auto& [_, video] : media_config->get_child("GetVideoSources"))
				response_node.add("tmd:Token", video.get<std::string>("token"));
		}
		envelope_tree.put_child("s:Body.tmd:" + name() + "Response", response_node);

		pt::ptree root_tree;
		root_tree.put_child("s:Envelope", envelope_tree);

		std::ostringstream os;
		pt::write_xml(os, root_tree);

		utility::http::fillResponseWithHeaders(*response, os.str());
	}
};

namespace
{
using namespace utility::soap;
using auth::SECURITY_LEVELS;
using device_io::RelayMode;
using device_io::RelaySettings;
constexpr auto DeviceIoAction = "http://www.onvif.org/ver10/deviceio/wsdl";
constexpr auto GetDigitalInputOptions = "GetDigitalInputConfigurationOptions";
constexpr auto SetDigitalInputConfigurations = "SetDigitalInputConfigurations";

struct InvalidDigitalInputSettings
{
	std::string token;
};

SECURITY_LEVELS IoAccess(std::string_view operation)
{
	if (operation == "GetDigitalInputs" || operation == GetDigitalInputOptions)
		return SECURITY_LEVELS::READ_SYSTEM;
	if (operation == "GetRelayOutputs")
		return SECURITY_LEVELS::READ_MEDIA;
	if (operation.starts_with("Set"))
		return SECURITY_LEVELS::ACTUATE;
	return SECURITY_LEVELS::PRE_AUTH;
}

struct ModeError : std::invalid_argument
{
	using std::invalid_argument::invalid_argument;
};

device_io::InputIdleStatesByToken ReadDigitalInputSettings(ArgumentReader& args)
{
	device_io::InputIdleStatesByToken settings;
	while (const auto input = args.Optional("DigitalInputs", SERVICE_URI::DEVICEIO))
	{
		input->Contents(true);
		const auto& node = input->Node();
		const auto token = node.get_optional<std::string>("<xmlattr>.token");
		if (!token || !g_utf8_validate(token->data(), token->size(), nullptr) ||
				g_utf8_strlen(token->data(), token->size()) > 64)
			throw RequestFault::InvalidArgs;
		const auto idleState = node.get_optional<std::string>("<xmlattr>.IdleState");
		std::optional<bool> idleClosed;
		if (idleState)
		{
			if (*idleState != "open" && *idleState != "closed")
				throw InvalidDigitalInputSettings{*token};
			idleClosed = *idleState == "closed";
		}
		if (!settings.emplace(*token, idleClosed).second)
			throw InvalidDigitalInputSettings{*token};
	}
	args.Finish();
	if (settings.empty())
		throw RequestFault::InvalidArgs;
	return settings;
}

std::chrono::milliseconds ReadDelay(const std::string& duration, RelayMode mode)
{
	static const std::regex syntax(
			R"(^\s*(-)?P(?:([0-9]+)Y)?(?:([0-9]+)M)?(?:([0-9]+)D)?(T(?:([0-9]+)H)?(?:([0-9]+)M)?(?:([0-9]+(?:\.[0-9]*)?|\.[0-9]+)S)?)?\s*$)");
	std::smatch parts;
	if (!std::regex_match(duration, parts, syntax) ||
			(parts[5].matched ? !(parts[6].matched || parts[7].matched || parts[8].matched)
												: !(parts[2].matched || parts[3].matched || parts[4].matched)))
		throw ModeError("Invalid relay delay");
	if (mode == RelayMode::Bistable)
		return std::chrono::milliseconds(0);

	const auto number = [&](int index) {
		return parts[index].matched ? std::stod(parts[index].str()) : 0.0;
	};
	const auto seconds = number(4) * 86400 + number(6) * 3600 + number(7) * 60 + number(8);
	if (parts[1].matched || number(2) != 0 || number(3) != 0 || seconds < std::chrono::duration<double>(device_io::MinRelayDelay).count() ||
			seconds > std::chrono::duration<double>(device_io::MaxRelayDelay).count())
		throw ModeError("Unsupported monostable relay delay");
	return std::chrono::milliseconds(std::llround(seconds * 1000));
}

RelaySettings ReadRelaySettings(ArgumentReader properties)
{
	properties.Contents();
	const auto mode = properties.Required("Mode", TypesNamespace).Text(16);
	const auto delay = properties.Required("DelayTime", TypesNamespace).Text(128);
	const auto idle = properties.Required("IdleState", TypesNamespace).Text(8);
	properties.Finish();
	if (mode != "Bistable" && mode != "Monostable")
		throw ModeError("Unsupported relay mode");
	if (idle != "open" && idle != "closed")
		throw RequestFault::InvalidArgs;
	const auto relayMode = mode == "Bistable" ? RelayMode::Bistable : RelayMode::Monostable;
	return {relayMode, ReadDelay(delay, relayMode), idle == "closed"};
}

std::string WriteDelay(std::chrono::milliseconds delay)
{
	auto seconds = std::format("{:.3f}", std::chrono::duration<double>(delay).count());
	seconds.erase(seconds.find_last_not_of('0') + 1);
	if (seconds.ends_with('.'))
		seconds.pop_back();
	return "PT" + seconds + "S";
}

class IoHandler : public OnvifRequestBase
{
public:
	IoHandler(const std::map<std::string, std::string>& ns, const std::shared_ptr<pt::ptree>& configs,
			const std::shared_ptr<IOnvifServer>& server, const std::string& operation, bool deviceIo)
			: OnvifRequestBase(operation, IoAccess(operation), ns, configs), server_(server),
				deviceIo_(deviceIo), deviceWrapper_(!deviceIo || operation == "GetRelayOutputs" ||
						operation == "SetRelayOutputState")
	{
	}

	void operator()(std::shared_ptr<HttpServer::Response> response, std::shared_ptr<HttpServer::Request> request) override
	{
		auto namespaces = ns_;
		namespaces["tds"] = SERVICE_URI::DEVICE;
		namespaces["ter"] = "http://www.onvif.org/ver10/error";
		auto envelope = getEnvelopeTree(namespaces);
		auto& body = envelope.put_child("s:Body", {});
		auto writer = utility::http::ClientErrorDefaultWriter;
		try
		{
			pt::ptree document;
			std::istringstream input(request->content.string());
			pt::read_xml(input, document, pt::xml_parser::no_comments);
			const auto operation = ReadOperation(document, name(),
					deviceWrapper_ ? SERVICE_URI::DEVICE : SERVICE_URI::DEVICEIO);
			const auto type = request->header.find("Content-Type");
			const auto contentType = type == request->header.end() ? std::string_view{} : std::string_view(type->second);
			if (!CheckAction(operation, contentType, std::string(deviceIo_ ? DeviceIoAction : SERVICE_URI::DEVICE) + "/" + name()))
				throw RequestFault::TagMismatch;
			ArgumentReader args(operation);
			args.Contents();
			body.add_child((deviceWrapper_ ? "tds:" : "tmd:") + name() + "Response", Run(args));
			writer = utility::http::NoErrorDefaultWriter;
		}
		catch (RequestFault fault)
		{
			AddRequestFault(body, fault);
		}
		catch (const device_io::UnknownDigitalInput& fault)
		{
			AddFault(body, "s:Sender", "ter:InvalidArgVal", "ter:NoConfig", fault.what());
		}
		catch (const InvalidDigitalInputSettings& fault)
		{
			AddFault(body, "s:Sender", "ter:InvalidArgVal", "ter:SettingsInvalid", "Invalid Digital Input settings");
			body.put("s:Fault.s:Detail.tmd:Token", fault.token);
		}
		catch (const device_io::UnknownRelay& fault)
		{
			AddFault(body, "s:Sender", "ter:InvalidArgVal", "ter:RelayToken", fault.what());
		}
		catch (const ModeError& fault)
		{
			AddFault(body, "s:Sender", "ter:InvalidArgVal", "ter:ModeError", fault.what());
		}
		catch (const std::invalid_argument& fault)
		{
			AddFault(body, "s:Sender", "ter:InvalidArgVal", "ter:ModeError", fault.what());
		}
		catch (const std::system_error&)
		{
			writer = utility::http::ServerErrorDefaultWriter;
			AddFault(body, "s:Receiver", "ter:Action", "", "Could not persist device I/O settings");
		}
		pt::ptree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		pt::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(), writer);
	}

private:
	pt::ptree Run(ArgumentReader& args)
	{
		const auto controller = server_->GetServerConfigs()->device_io;
		pt::ptree result;
		if (name() == "GetServiceCapabilities")
		{
			args.Finish();
			result.put_child("tmd:Capabilities", DeviceIOCapabilities(*server_));
		}
		else if (name() == "GetDigitalInputs")
		{
			args.Finish();
			if (const auto state = controller ? controller->GetSnapshot() : nullptr)
				for (const auto& input : state->inputs)
				{
					pt::ptree entity;
					entity.put("<xmlattr>.token", input.token);
					entity.put("<xmlattr>.IdleState", input.idleClosed ? "closed" : "open");
					result.add_child("tmd:DigitalInputs", entity);
				}
		}
		else if (name() == GetDigitalInputOptions)
		{
			const auto selected = args.Optional("Token", SERVICE_URI::DEVICEIO);
			args.Finish();
			if (selected)
			{
				const auto token = selected->Text(64);
				const auto state = controller ? controller->GetSnapshot() : nullptr;
				if (!state || std::ranges::find(state->inputs, token, &device_io::InputState::token) == state->inputs.end())
					throw device_io::UnknownDigitalInput();
			}
			auto& options = result.put_child("tmd:DigitalInputOptions", {});
			options.add("tmd:IdleState", "open");
			options.add("tmd:IdleState", "closed");
		}
		else if (name() == SetDigitalInputConfigurations)
		{
			const auto settings = ReadDigitalInputSettings(args);
			if (!controller)
				throw device_io::UnknownDigitalInput();
			controller->SetInputIdleStates(settings);
		}
		else if (name() == "GetRelayOutputs")
		{
			args.Finish();
			if (controller)
				for (const auto& relay : controller->GetConfiguration().relays)
				{
					pt::ptree entity;
					entity.put("<xmlattr>.token", relay.token);
					entity.put("tt:Properties.tt:Mode", relay.settings.mode == RelayMode::Bistable ? "Bistable" : "Monostable");
					entity.put("tt:Properties.tt:DelayTime", WriteDelay(relay.settings.delay));
					entity.put("tt:Properties.tt:IdleState", relay.settings.idleClosed ? "closed" : "open");
					result.add_child("tds:RelayOutputs", entity);
				}
		}
		else if (name() == "GetRelayOutputOptions")
		{
			const auto selected = args.Optional("RelayOutputToken", SERVICE_URI::DEVICEIO);
			const auto token = selected ? std::optional(selected->Text(64)) : std::nullopt;
			args.Finish();
			if (const auto state = controller ? controller->GetSnapshot() : nullptr)
				for (const auto& relay : state->relays)
					if (!token || *token == relay.token)
					{
						pt::ptree options;
						options.put("<xmlattr>.token", relay.token);
						options.add("tmd:Mode", "Bistable");
						options.add("tmd:Mode", "Monostable");
						options.put("tmd:DelayTimes", std::format("{} {}",
								std::chrono::duration<double>(device_io::MinRelayDelay).count(),
								std::chrono::duration<double>(device_io::MaxRelayDelay).count()));
						result.add_child("tmd:RelayOutputOptions", options);
					}
		}
		else if (name() == "SetRelayOutputState")
		{
			const auto token = args.Required("RelayOutputToken", SERVICE_URI::DEVICE).Text(64);
			const auto state = args.Required("LogicalState", SERVICE_URI::DEVICE).Text(8);
			args.Finish();
			if (state != "active" && state != "inactive")
				throw RequestFault::InvalidArgs;
			if (!controller)
				throw device_io::UnknownRelay();
			controller->SetRelayState(token, state == "active");
		}
		else
		{
			std::string token;
			RelaySettings settings;
			if (deviceIo_)
			{
				auto relay = args.Required("RelayOutput", SERVICE_URI::DEVICEIO);
				relay.Contents(true);
				const auto attr = relay.Node().get_optional<std::string>("<xmlattr>.token");
				if (!attr || attr->empty() || attr->size() > 64)
					throw RequestFault::InvalidArgs;
				token = *attr;
				settings = ReadRelaySettings(relay.Required("Properties", TypesNamespace));
			}
			else
			{
				token = args.Required("RelayOutputToken", SERVICE_URI::DEVICE).Text(64);
				settings = ReadRelaySettings(args.Required("Properties", SERVICE_URI::DEVICE));
			}
			args.Finish();
			if (!controller)
				throw device_io::UnknownRelay();
			controller->SetRelaySettings(token, settings);
		}
		return result;
	}

	const std::shared_ptr<IOnvifServer> server_;
	const bool deviceIo_;
	const bool deviceWrapper_;
};
}

HandlerSP MakeDeviceIoHandler(const std::map<std::string, std::string>& namespaces,
		const std::shared_ptr<pt::ptree>& configs, const std::shared_ptr<IOnvifServer>& server,
		const std::string& operation, bool deviceIo)
{
	return std::make_shared<IoHandler>(namespaces, configs, server, operation, deviceIo);
}

DeviceIOService::DeviceIOService(const std::string& service_uri, const std::string& service_name,
																 std::shared_ptr<IOnvifServer> srv)
		: IOnvifService(service_uri, service_name, srv)
{
	for (const auto& operation : {GetVideoSources, GetAudioSources, GetAudioOutputs})
		requestHandlers_.push_back(std::make_shared<DeviceIOHandler>(xml_namespaces_, configs_ptree_, srv, operation));
	for (const auto* operation : {"GetServiceCapabilities", "GetDigitalInputs", GetDigitalInputOptions,
			SetDigitalInputConfigurations, "GetRelayOutputs", "GetRelayOutputOptions", "SetRelayOutputState",
			"SetRelayOutputSettings"})
		requestHandlers_.push_back(MakeDeviceIoHandler(xml_namespaces_, configs_ptree_, srv, operation, true));
}

} // namespace osrv
