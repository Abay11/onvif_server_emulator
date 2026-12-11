#include "osd_handlers.h"
#include "../Server.h"
#include "../onvif/OnvifRequest.h"
#include "../utility/HttpHelper.h"
#include "../utility/MediaProfilesManager.h"
#include "../utility/OsdCatalog.h"
#include "../utility/SoapHelper.h"

#include <boost/property_tree/xml_parser.hpp>

namespace osrv
{
namespace
{
using namespace utility::soap;
using Tree = boost::property_tree::ptree;
using osd::Error;
using osd::Fault;
constexpr auto Media = "http://www.onvif.org/ver20/media/wsdl";

Tree WriteColor(const osd::Color& color)
{
	Tree node;
	node.put("<xmlattr>.Transparent", color.transparency);
	node.put("tt:Color.<xmlattr>.X", color.red);
	node.put("tt:Color.<xmlattr>.Y", color.green);
	node.put("tt:Color.<xmlattr>.Z", color.blue);
	node.put("tt:Color.<xmlattr>.Colorspace", osd::ColorSpace);
	return node;
}

Tree WritePort(const osd::PortBinding& binding)
{
	Tree result;
	result.put("<xmlattr>.Kind", osd::PortKindName(binding.kind));
	result.put("<xmlattr>.Token", binding.token);
	return result;
}

Tree WriteOverlay(const osd::Overlay& overlay, const osd::Catalog& catalog)
{
	Tree result;
	result.put("<xmlattr>.token", overlay.token);
	result.put("tt:VideoSourceConfigurationToken", overlay.source);
	result.put("tt:Type", overlay.image.empty() ? "Text" : "Image");
	result.put("tt:Position.tt:Type", overlay.position);
	if (overlay.position == "Custom")
	{
		result.put("tt:Position.tt:Pos.<xmlattr>.x", overlay.x);
		result.put("tt:Position.tt:Pos.<xmlattr>.y", overlay.y);
	}
	if (!overlay.image.empty())
	{
		result.put("tt:Image.tt:ImgPath", catalog.ImageUri(overlay.image));
		return result;
	}

	Tree text;
	text.put("<xmlattr>.IsPersistentText", "true");
	text.put("tt:Type", overlay.textType);
	if (overlay.textType == "Date" || overlay.textType == "DateAndTime")
		text.put("tt:DateFormat", overlay.dateFormat);
	if (overlay.textType == "Time" || overlay.textType == "DateAndTime")
		text.put("tt:TimeFormat", overlay.timeFormat);
	text.put("tt:FontSize", overlay.fontSize);
	text.add_child("tt:FontColor", WriteColor(overlay.foreground));
	text.add_child("tt:BackgroundColor", WriteColor(overlay.background));
	if (overlay.textType == "Plain")
		text.put("tt:PlainText", overlay.text);
	text.put("tt:Extension.osd:FontFamily", overlay.family);
	if (!overlay.fields.empty())
	{
		auto& fields = text.add_child("tt:Extension.osd:Fields", {});
		for (const auto& field : overlay.fields)
			fields.add("osd:Field", field);
	}
	if (!overlay.ports.empty())
	{
		auto& ports = text.add_child("tt:Extension.osd:Ports", {});
		for (const auto& port : overlay.ports)
			ports.add_child("osd:Port", WritePort(port));
	}
	result.add_child("tt:TextString", text);
	return result;
}

Tree Range(int min, int max)
{
	Tree range;
	range.put("tt:Min", min);
	range.put("tt:Max", max);
	return range;
}

Tree Options(const osd::Catalog& catalog)
{
	const auto imageLimit = catalog.ImageLimit();
	Tree result;
	auto& limits = result.add_child("tt:MaximumNumberOfOSDs.<xmlattr>", {});
	limits.put("Total", osd::MaxTotal);
	for (auto type : {"PlainText", "Date", "Time", "DateAndTime"})
		limits.put(type, osd::MaxText);
	limits.put("Image", imageLimit);
	result.add("tt:Type", "Text");
	if (imageLimit)
		result.add("tt:Type", "Image");
	for (const auto position : osd::Positions)
		result.add("tt:PositionOption", position);
	auto& text = result.add_child("tt:TextOption", {});
	for (const auto type : osd::TextTypes)
		text.add("tt:Type", type);
	text.add_child("tt:FontSizeRange", Range(osd::MinFontSize, osd::MaxFontSize));
	for (const auto format : osd::DateFormats)
		text.add("tt:DateFormat", format);
	for (const auto format : osd::TimeFormats)
		text.add("tt:TimeFormat", format);
	for (const auto name : {"tt:FontColor", "tt:BackgroundColor"})
	{
		auto& entry = text.add_child(name, {});
		auto& range = entry.add_child("tt:Color.tt:ColorspaceRange", {});
		for (const auto axis : {"tt:X", "tt:Y", "tt:Z"})
			range.add_child(axis, Range(osd::MinRgb, osd::MaxRgb));
		range.put("tt:Colorspace", osd::ColorSpace);
		entry.add_child("tt:Transparent", Range(0, osd::MaxTransparency));
	}
	auto& extension = text.add_child("tt:Extension", {});
	extension.put("osd:FontFamily", osd::FontFamily);
	for (const auto field : osd::Fields)
		extension.add("osd:Field", field);
	for (const auto& port : catalog.Ports())
		extension.add_child("osd:Port", WritePort(port));
	if (imageLimit)
	{
		auto& option = result.add_child("tt:ImageOption", {});
		for (const auto& [id, _] : catalog.Assets())
			option.add("tt:ImagePath", catalog.ImageUri(id));
	}
	return result;
}

std::optional<std::string> OptionalText(ArgumentReader& reader, std::string_view name, std::string_view ns)
{
	if (auto child = reader.Optional(name, ns))
		return child->Text();
	return {};
}

osd::Color ReadColor(ArgumentReader& reader)
{
	reader.Contents(true);
	auto color = reader.Required("Color", TypesNamespace);
	color.Contents(true);
	reader.Finish();
	color.Finish();
	const auto& node = color.Node();
	const auto space = node.get<std::string>("<xmlattr>.Colorspace", "http://www.onvif.org/ver10/colorspace/YCbCr");
	if (space != osd::ColorSpace)
		throw Error(Fault::ConfigModify, "Unsupported OSD color space");
	int transparency = 0;
	if (reader.Node().get_child_optional("<xmlattr>.Transparent"))
		transparency = reader.Node().get<int>("<xmlattr>.Transparent");
	return {node.get<double>("<xmlattr>.X"), node.get<double>("<xmlattr>.Y"), node.get<double>("<xmlattr>.Z"),
					transparency};
}

struct ParsedOverlay
{
	osd::Overlay value;
	bool preserveFamily = true, preserveFields = true, preservePorts = true;
};

ParsedOverlay ParseOverlay(ArgumentReader reader, const osd::Catalog& catalog)
{
	reader.Contents(true);
	ParsedOverlay result;
	auto& overlay = result.value;
	overlay.token = reader.Node().get<std::string>("<xmlattr>.token", "");
	auto source = reader.Required("VideoSourceConfigurationToken", TypesNamespace);
	source.Finish();
	overlay.source = source.Node().data();
	const auto type = reader.Required("Type", TypesNamespace).Text();
	auto placement = reader.Required("Position", TypesNamespace);
	placement.Contents(true);
	overlay.position = placement.Required("Type", TypesNamespace).Text();
	if (auto pos = placement.Optional("Pos", TypesNamespace))
	{
		pos->Contents(true);
		pos->Finish();
		if (overlay.position != "Custom")
			throw Error(Fault::ConfigModify, "Coordinates require a Custom OSD position");
		overlay.x = pos->Node().get<double>("<xmlattr>.x");
		overlay.y = pos->Node().get<double>("<xmlattr>.y");
	}
	else if (overlay.position == "Custom")
		throw Error(Fault::ConfigModify, "Custom OSD position requires coordinates");
	placement.Finish();

	if (type == "Image")
	{
		auto image = reader.Required("Image", TypesNamespace);
		image.Contents(true);
		overlay.image = catalog.ImageId(image.Required("ImgPath", TypesNamespace).Text());
		image.Finish();
	}
	else if (type == "Text")
	{
		auto text = reader.Required("TextString", TypesNamespace);
		text.Contents(true);
		const auto persistent = text.Node().get<std::string>("<xmlattr>.IsPersistentText", "true");
		if (persistent != "true" && persistent != "1")
			throw Error(Fault::ConfigModify, "Temporary OSD text is unsupported");
		overlay.textType = text.Required("Type", TypesNamespace).Text();
		const auto date = OptionalText(text, "DateFormat", TypesNamespace);
		const auto time = OptionalText(text, "TimeFormat", TypesNamespace);
		if ((overlay.textType == "Date" || overlay.textType == "DateAndTime") && !date)
			throw Error(Fault::ConfigModify, "Date format is required");
		if ((overlay.textType == "Time" || overlay.textType == "DateAndTime") && !time)
			throw Error(Fault::ConfigModify, "Time format is required");
		if (date)
			overlay.dateFormat = *date;
		if (time)
			overlay.timeFormat = *time;
		if (auto size = text.Optional("FontSize", TypesNamespace))
		{
			size->Text();
			overlay.fontSize = size->Node().get_value<int>();
		}
		if (auto foreground = text.Optional("FontColor", TypesNamespace))
			overlay.foreground = ReadColor(*foreground);
		if (auto background = text.Optional("BackgroundColor", TypesNamespace))
			overlay.background = ReadColor(*background);
		overlay.text = OptionalText(text, "PlainText", TypesNamespace).value_or("");
		if (auto extension = text.Optional("Extension", TypesNamespace))
		{
			extension->Contents(true);
			if (auto family = OptionalText(*extension, "FontFamily", osd::Extension))
			{
				result.preserveFamily = false;
				overlay.family = *family;
			}
			if (auto fields = extension->Optional("Fields", osd::Extension))
			{
				result.preserveFields = false;
				fields->Contents();
				while (auto field = fields->Optional("Field", osd::Extension))
					overlay.fields.push_back(field->Text());
				fields->Finish();
			}
			if (auto ports = extension->Optional("Ports", osd::Extension))
			{
				result.preservePorts = false;
				ports->Contents();
				while (auto port = ports->Optional("Port", osd::Extension))
				{
					port->Contents(true);
					port->Finish();
					const auto& attributes = port->Node().get_child("<xmlattr>");
					for (const auto& [key, _] : attributes)
						if (key != "Kind" && key != "Token" && key != "xmlns" && !key.starts_with("xmlns:"))
							throw RequestFault::InvalidArgs;
					overlay.ports.push_back({osd::ParsePortKind(attributes.get<std::string>("Kind")),
							attributes.get<std::string>("Token")});
				}
				ports->Finish();
			}
			extension->Finish();
		}
		text.Finish();
	}
	else
		throw Error(Fault::ConfigModify, "Unsupported OSD type");
	reader.Finish();
	return result;
}

enum class Operation
{
	List,
	Options,
	Create,
	Set,
	Delete
};

class Handler : public OnvifRequestBase
{
public:
	Handler(std::string name, Operation operation, const std::map<std::string, std::string>& ns,
					const std::shared_ptr<Tree>& configs, IOnvifServer& server)
			: OnvifRequestBase(name,
												 operation == Operation::List || operation == Operation::Options
														 ? auth::SECURITY_LEVELS::READ_MEDIA
														 : auth::SECURITY_LEVELS::ACTUATE,
												 ns, configs),
				operation_(operation), server_(server)
	{
	}

	OVERLOAD_REQUEST_HANDLER
	{
		auto namespaces = ns_;
		namespaces["ter"] = "http://www.onvif.org/ver10/error";
		namespaces["osd"] = osd::Extension;
		auto envelope = getEnvelopeTree(namespaces);
		auto& body = envelope.add_child("s:Body", {});
		auto writer = utility::http::NoErrorDefaultWriter;
		try
		{
			Tree document;
			std::istringstream input(request->content.string());
			boost::property_tree::read_xml(input, document, boost::property_tree::xml_parser::no_comments);
			const auto operation = ReadOperation(document, name(), Media);
			const auto contentType = request->header.find("Content-Type");
			if (!CheckAction(operation, contentType == request->header.end() ? "" : contentType->second,
											 std::string(Media) + "/" + name()))
				throw RequestFault::TagMismatch;
			body.add_child("tr2:" + name() + "Response", Run(ArgumentReader(operation)));
		}
		catch (const Error& error)
		{
			writer = utility::http::ClientErrorDefaultWriter;
			if (error.fault == Fault::NoConfig)
				AddFault(body, "s:Sender", "ter:InvalidArgVal", "ter:NoConfig", error.what());
			else
			{
				writer = utility::http::ServerErrorDefaultWriter;
				if (error.fault == Fault::MaxOSDs && operation_ == Operation::Create)
					AddFault(body, "s:Receiver", "ter:Action", "ter:MaxOSDs", error.what());
				else
					AddFault(body, "s:Receiver", "ter:InvalidArgVal", "ter:ConfigModify", error.what());
			}
		}
		catch (RequestFault fault)
		{
			writer = utility::http::ClientErrorDefaultWriter;
			AddRequestFault(body, fault);
		}
		catch (const boost::property_tree::ptree_error&)
		{
			writer = utility::http::ClientErrorDefaultWriter;
			AddRequestFault(body, RequestFault::InvalidArgs);
		}
		Tree root;
		root.add_child("s:Envelope", envelope);
		std::ostringstream xml;
		boost::property_tree::write_xml(xml, root);
		utility::http::fillResponseWithHeaders(*response, xml.str(), writer);
	}

private:
	Tree Run(ArgumentReader args)
	{
		const auto& catalog = server_.GetServerConfigs()->osd;
		if (!catalog)
			throw Error(Fault::ConfigModify, "OSD is unavailable");
		const auto& manager = *server_.MediaProfilesManager();
		const auto lock = manager.Lock();
		const auto exists = [&](const std::string& token) {
			try
			{
				manager.GetConfigByToken(token, "VideoSource");
				return true;
			}
			catch (const no_config&)
			{
				return false;
			}
		};
		const auto requireSource = [&](const std::string& token) {
			if (!exists(token))
				throw Error(Fault::NoConfig, "Unknown video source configuration token");
		};

		args.Contents();
		Tree result;
		if (operation_ == Operation::List)
		{
			const auto osdToken = OptionalText(args, "OSDToken", Media);
			const auto source = OptionalText(args, "ConfigurationToken", Media);
			args.Finish();
			auto snapshot = catalog->Snapshot();
			for (const auto& overlay : *snapshot)
				if ((osdToken ? overlay.token == *osdToken : !source || overlay.source == *source) && exists(overlay.source))
					result.add_child("tr2:OSDs", WriteOverlay(overlay, *catalog));
			if (osdToken && result.empty())
				throw Error(Fault::NoConfig, "Unknown OSD token");
		}
		else if (operation_ == Operation::Options || operation_ == Operation::Delete)
		{
			const auto token =
					OptionalText(args, operation_ == Operation::Options ? "ConfigurationToken" : "OSDToken", Media);
			args.Finish();
			if (!token || token->empty())
				throw Error(Fault::NoConfig, "Missing configuration token");
			if (operation_ == Operation::Options)
			{
				requireSource(*token);
				result.add_child("tr2:OSDOptions", Options(*catalog));
			}
			else
				catalog->Delete(*token);
		}
		else
		{
			auto element = args.Required("OSD", Media);
			args.Finish();
			if (operation_ == Operation::Set)
			{
				const auto token = element.Node().get<std::string>("<xmlattr>.token", "");
				const auto snapshot = catalog->Snapshot();
				const auto entry = std::ranges::find(*snapshot, token, &osd::Overlay::token);
				if (entry == snapshot->end() || !exists(entry->source))
					throw Error(Fault::NoConfig, "Unknown OSD token");
			}
			auto parsed = ParseOverlay(element, *catalog);
			if (operation_ == Operation::Create)
			{
				requireSource(parsed.value.source);
				result.put("tr2:OSDToken", catalog->Create(std::move(parsed.value)));
			}
			else
				catalog->Set(std::move(parsed.value), parsed.preserveFamily, parsed.preserveFields, {},
						parsed.preservePorts);
		}
		return result;
	}

	Operation operation_;
	IOnvifServer& server_;
};
} // namespace

void AddOsdHandlers(std::vector<std::shared_ptr<OnvifRequestBase>>& handlers,
										const std::map<std::string, std::string>& namespaces, const std::shared_ptr<Tree>& configs,
										IOnvifServer& server)
{
	for (const auto& [name, operation] : {std::pair{"GetOSDs", Operation::List},
																				{"GetOSDOptions", Operation::Options},
																				{"CreateOSD", Operation::Create},
																				{"SetOSD", Operation::Set},
																				{"DeleteOSD", Operation::Delete}})
		handlers.push_back(std::make_shared<Handler>(name, operation, namespaces, configs, server));
}
} // namespace osrv
