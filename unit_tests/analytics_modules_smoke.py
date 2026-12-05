#!/usr/bin/env python3
"""Check module options, mutations, access and restart with a disposable topology."""
import argparse
from contextlib import contextmanager
import http.client
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

from authentication_smoke import token as username_token
from metadata_restart_smoke import ready

S = "http://www.w3.org/2003/05/soap-envelope"
T = "http://www.onvif.org/ver10/schema"
A = "http://www.onvif.org/ver20/analytics/wsdl"
D = "http://www.onvif.org/ver10/device/wsdl"
M = "http://www.onvif.org/ver10/media/wsdl"
M2 = "http://www.onvif.org/ver20/media/wsdl"
URN = "urn:onvif-server-emulator:analytics"
TRACKER = "ObjectTracker"
LIKELIHOOD = "ClassificationLikelihood"
BODY = "IncludeBodyDescriptor"
CONFIG = "AnalyticsConfig_0"
FLAGS = ("AnalyticsModuleSupport", "AnalyticsModuleOptionsSupported")


def config_token(value=CONFIG, prefix="m:"):
    return f"<{prefix}ConfigurationToken>{value}</{prefix}ConfigurationToken>"


def module(items="", name=TRACKER, module_type="osrv:ObjectTracker", binding=""):
    return (f'<m:AnalyticsModule Name="{name}" Type="{module_type}" {binding}>'
            f"<tt:Parameters>{items}</tt:Parameters></m:AnalyticsModule>")


def item(name, value):
    return f'<tt:SimpleItem Name="{name}" Value="{value}"/>'


@contextmanager
def server(binary, configs, port):
    log = configs.parent / "server.log"
    with log.open("w") as stream:
        process = subprocess.Popen([str(binary.resolve()), str(configs)], stdout=stream, stderr=stream)
        try:
            ready(process, port)
            yield
        except Exception:
            print(log.read_text()[-5000:], file=sys.stderr)
            raise
        finally:
            process.terminate()
            process.wait(15)


def run(args, configs):
    schemas = {}
    soap_schema = None
    if args.contract:
        from lxml import etree
        from xmlschema import XMLSchema11
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "experiments/rtsp_metadata"))
        from contract import checked_imports, load_service_schema
        imports = checked_imports(args.contract)
        soap_schema = XMLSchema11(str(imports["https://www.w3.org/2003/05/soap-envelope"]),
                                  uri_mapper={url: str(path) for url, path in imports.items()},
                                  allow="local", use_fallback=False)
        schemas = {ns: load_service_schema(args.contract, f"wsdl/ver{version}/{service}/wsdl/{service}.wsdl")
                   for ns, version, service in ((A, "20", "analytics"), (M, "10", "media"), (M2, "20", "media"))}

    def call(op, payload="", ns=A, service="analytics", fault=None, user=None, local=False):
        tag = op if local else "m:" + op
        xmlns = f' xmlns="{ns}"' if local else ""
        security = f"<s:Header>{username_token(*user)}</s:Header>" if user else ""
        request = (f'<s:Envelope xmlns:s="{S}" xmlns:m="{ns}" xmlns:tt="{T}" xmlns:osrv="{URN}">'
                   f"{security}<s:Body><{tag}{xmlns}>{payload}</{tag}></s:Body></s:Envelope>")
        connection = http.client.HTTPConnection("127.0.0.1", args.port, timeout=10)
        try:
            connection.request("POST", f"/onvif/{service}_service", request,
                               {"Content-Type": f'application/soap+xml; action="{ns}/{op}"'})
            response = connection.getresponse()
            raw = response.read()
            assert response.getheader("Content-Type").split(";")[0] == "application/soap+xml", (op, raw)
            body = ET.fromstring(raw).find(f"{{{S}}}Body")
            assert len(body) == 1, (op, raw)
            if fault:
                code, subcode, detail = fault
                assert response.status == (500 if code == "Receiver" else 400), (op, raw)
                assert body[0].tag == f"{{{S}}}Fault", raw
                node = body[0].find(f"{{{S}}}Code")
                assert node.findtext(f"{{{S}}}Value") == "s:" + code, raw
                node = node.find(f"{{{S}}}Subcode")
                assert node.findtext(f"{{{S}}}Value") == "ter:" + subcode, raw
                if detail:
                    assert node.findtext(f"{{{S}}}Subcode/{{{S}}}Value") == "ter:" + detail, raw
                if soap_schema:
                    soap_schema.validate(raw)
            else:
                assert response.status == 200 and body[0].tag == f"{{{ns}}}{op}Response", (op, raw)
                if ns in schemas:
                    for message in (request.encode(), raw):
                        schemas[ns].validate(etree.tostring(etree.fromstring(message).find(f"{{{S}}}Body")[0]))
            return body[0]
        finally:
            connection.close()

    def invalid(detail):
        return "Sender", "InvalidArgVal", detail

    def option(payload, **kwargs):
        return call("GetAnalyticsModuleOptions", payload, **kwargs)

    def verify_settings(likelihood, descriptor, user=None):
        def read(entries):
            tracker, = [entry for entry in entries if entry.get("Name") == TRACKER]
            assert tracker.get("Type") == "osrv:ObjectTracker"
            values = {n.get("Name"): n.get("Value") for n in tracker.findall(f"{{{T}}}Parameters/{{{T}}}SimpleItem")}
            assert set(values) == {LIKELIHOOD, BODY}
            assert float(values[LIKELIHOOD]) == likelihood and values[BODY] == descriptor, values

        result = call("GetAnalyticsModules", config_token(), user=user)
        read(result.findall(f"{{{A}}}AnalyticsModule"))
        for service, ns, op in (("media", M, "GetVideoAnalyticsConfigurations"),
                                ("media2", M2, "GetAnalyticsConfigurations")):
            result = call(op, ns=ns, service=service, user=user)
            config = result.find(f"{{{ns}}}Configurations[@token='{CONFIG}']")
            read(config.findall(f"{{{T}}}AnalyticsEngineConfiguration/{{{T}}}AnalyticsModule"))

    topology = configs / "channels.config"
    with server(args.binary, configs, args.port):
        direct = call("GetServiceCapabilities").find(f"{{{A}}}Capabilities")
        services = call("GetServices", "<m:IncludeCapability>1</m:IncludeCapability>", ns=D, service="device")
        discovered = services.find(f".//{{{A}}}Capabilities")
        assert direct.attrib == discovered.attrib and all(direct.get(flag) == "true" for flag in FLAGS)
        legacy = call("GetCapabilities", "<m:Category>All</m:Category>", ns=D, service="device")
        assert legacy.findtext(f".//{{{T}}}Analytics/{{{T}}}{FLAGS[0]}") == "true"

        supported = call("GetSupportedAnalyticsModules", config_token())
        types = {node.get("Name"): node for node in supported.findall(f".//{{{T}}}AnalyticsModuleDescription")}
        samples = call("GetSupportedMetadata").findall(f"{{{A}}}AnalyticsModule")
        assert {node.get("Type") for node in samples} == set(types)
        assert all(node.find(f"{{{A}}}SampleFrame") is not None for node in samples)
        tracker = types["osrv:ObjectTracker"]
        assert tracker.get("fixed") == "true" and tracker.get("maxInstances") == "1"
        assert {n.get("Name"): n.get("Type") for n in tracker.findall(f".//{{{T}}}SimpleItemDescription")} == {
            LIKELIHOOD: "xs:float", BODY: "xs:boolean"}
        verify_settings(1, "true")

        entry, = option(config_token())
        assert entry.attrib == {"Name": LIKELIHOOD, "AnalyticsModule": "osrv:ObjectTracker"}
        assert [float(node.text) for node in entry.find(f"{{{T}}}FloatRange")] == [0, 1]
        for request, local in (
                ("<m:Type>osrv:ObjectTracker</m:Type>" + config_token(), False),
                (f'<m:Type xmlns:alias="{URN}"> alias:ObjectTracker </m:Type>' + config_token(), False),
                (f'<m:Type xmlns="{URN}">ObjectTracker</m:Type>' + config_token(), False),
                (f'<Type xmlns:v="{URN}">v:ObjectTracker</Type>' + config_token(prefix=""), True)):
            filtered, = option(request, local=local)
            assert ET.tostring(filtered) == ET.tostring(entry)
        assert len(option("<m:Type>osrv:FaceRecognition</m:Type>" + config_token())) == 0
        assert len(option(config_token("EmptyModules"))) == 0
        for module_type, config in (("osrv:Unknown", CONFIG), ("osrv:ObjectTracker", "EmptyModules"),
                                    ("unbound:ObjectTracker", CONFIG)):
            option(f"<m:Type>{module_type}</m:Type>" + config_token(config), fault=invalid("TypeNotExistent"))
        option(config_token("missing"), fault=invalid("NoConfig"))

        call("ModifyAnalyticsModules", config_token() + module(item(LIKELIHOOD, "0.375")))
        verify_settings(0.375, "true")
        call("ModifyAnalyticsModules", config_token() + module(item(BODY, "0"), module_type="alias:ObjectTracker",
                                                              binding=f'xmlns:alias="{URN}"'))
        verify_settings(0.375, "false")
        saved = topology.read_bytes()
        fixed = "Sender", "Action", "FixedModules"
        delete = f"<m:AnalyticsModuleName>{TRACKER}</m:AnalyticsModuleName>"
        for op, payload, fault in (
                ("CreateAnalyticsModules", config_token() + module(name="new"), fixed),
                ("CreateAnalyticsModules", config_token() + module(module_type="osrv:Unknown"), invalid("InvalidModule")),
                ("CreateAnalyticsModules", config_token("missing") + module(), invalid("NoConfig")),
                ("CreateAnalyticsModules", config_token(), invalid("InvalidModule")),
                ("CreateAnalyticsModules", config_token() + module(name="new") * 2, invalid("InvalidModule")),
                ("DeleteAnalyticsModules", config_token() + delete, fixed),
                ("DeleteAnalyticsModules", config_token("missing") + delete, invalid("NoConfig")),
                ("DeleteAnalyticsModules", config_token() + delete.replace(TRACKER, "unknown"), invalid("NameNotExistent")),
                ("DeleteAnalyticsModules", config_token() + delete * 2, invalid("NameNotExistent")),
                ("ModifyAnalyticsModules", config_token() + module(module_type="osrv:FaceRecognition"),
                 ("Receiver", "Action", "TypeChangeProhibited"))):
            call(op, payload, fault=fault)
        assert topology.read_bytes() == saved
        verify_settings(0.375, "false")

    common_file = configs / "common.config"
    common = json.loads(common_file.read_text())
    common["authentication"] = "ws-security"
    common_file.write_text(json.dumps(common))
    with server(args.binary, configs, args.port):
        user = ("u", "u1")
        verify_settings(0.375, "false", user=user)
        option(config_token(), user=user)
        for op, payload in (("CreateAnalyticsModules", module(name="new")),
                            ("ModifyAnalyticsModules", module(item(BODY, "true"))),
                            ("DeleteAnalyticsModules", delete)):
            call(op, config_token() + payload, user=user, fault=("Sender", "NotAuthorized", None))
        assert topology.read_bytes() == saved
        verify_settings(0.375, "false", user=user)
    print("PASS Analytics module options, fixed lifecycle, capabilities, access and cross-service restart readback")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    parser.add_argument("--contract", type=Path)
    parser.add_argument("--port", type=int, default=18080)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="osrv-module-smoke-") as directory:
        configs = Path(directory) / "configs"
        shutil.copytree(Path(__file__).resolve().parents[1] / "server_configs", configs)
        common = configs / "common.config"
        data = json.loads(common.read_text())
        data["authentication"] = "none"
        data["addresses"].update(ipv4="127.0.0.1", http_port=str(args.port), rtsp_port="18554")
        data["https"]["enabled"] = False
        data["rtsp_metadata"]["enabled"] = False
        common.write_text(json.dumps(data))
        (configs / "discovery.config").write_text(json.dumps({"enabled": False, "interface_ipv4": "127.0.0.1"}))

        topology = configs / "channels.config"
        data = json.loads(topology.read_text())
        media = data["channels"][0]["media"]
        media["MediaProfiles"][0]["Metadata"] = ""
        media["Analytics"].append({"token": "EmptyModules", "Name": "Empty", "rules": [],
                                   "supportedSceneModules": [], "sceneModules": []})
        media["VideoSource"][0]["CompatibleAnalyticsConfigurations"].append("EmptyModules")
        topology.write_text(json.dumps(data))

        device = configs / "device.config"
        data = json.loads(device.read_text())
        data["GetCapabilities"]["Analytics"][FLAGS[0]] = False
        next(service for service in data["GetServices"] if service["namespace"] == A)["Capabilities"].update(
            {flag: False for flag in FLAGS})
        device.write_text(json.dumps(data))
        run(args, configs)


if __name__ == "__main__":
    main()
