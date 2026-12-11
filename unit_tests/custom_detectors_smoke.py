#!/usr/bin/env python3
"""Check persistence, live custom events, discovery, filters and scoped metadata."""
import argparse
from contextlib import ExitStack
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from xml.sax.saxutils import escape

from lxml import etree

from detectors_ui_smoke import BASE, api, wait
from event_delivery_smoke import A, CONCRETE, CONCRETE_SET, E, S, T, TOPICS, W, call, check_filter_faults
from metadata_configuration_smoke import stream_path
from network_smoke import soap
from rtsp_backchannel_smoke import clone_channel
from rtsp_metadata_smoke import Receiver
from system_journal_smoke import journal

ROOT = Path(__file__).resolve().parents[1]
ENDPOINT = BASE + "/onvif/event_service"
CUSTOM = "urn:onvif-server-emulator:custom-events"
WSTOP = "http://docs.oasis-open.org/wsn/t-1"
XSD = "http://www.w3.org/2001/XMLSchema"
ANALYTICS = "http://www.onvif.org/ver20/analytics/wsdl"
DETECTORS = BASE + "/admin/api/detectors"
TEXT = ' <&"\t\n\r '
DATA = [
    dict(Name="Text", Type="string", Mode="fixed", Value=TEXT),
    dict(Name="Count", Type="int", Mode="range", Min="-2147483648", Max="-2147483648"),
    dict(Name="Ratio", Type="double", Mode="fixed", Value="1.2345678901234567"),
    dict(Name="Alarm", Type="boolean", Mode="set", Values=["1"]),
]


def definition(parent="tns1:RuleEngine", name="Alarm.test"):
    return dict(Name="Lab alarm", ParentTopic=parent, EventName=name, Enabled=True,
                AutoGenerateEvents=False, EventGenerationTimeout="1",
                Source=[dict(Name="Location", Kind="fixed", Value="Lab"),
                        dict(Name="Camera", Kind="channel", Value="Channel0")],
                Data=deepcopy(DATA))


def change(action, identifier, value=None, *, revision=None, expected=200):
    command = dict(action="custom_" + action, id=identifier)
    if action != "run":
        command["revision"] = api()["event_revision"] if revision is None else revision
    if value is not None:
        command["definition"] = value
    return api(command=command, expected=expected)


def configure(configs, static):
    shutil.copytree(ROOT / "server_configs", configs)
    file = configs / "common.config"
    common = json.loads(file.read_text())
    common["authentication"] = "none"
    file.write_text(json.dumps(common))
    file = configs / "channels.config"
    topology = json.loads(file.read_text())
    topology["channels"].append(clone_channel(topology["channels"][0], 1))
    for channel in topology["channels"]:
        channel["audioOutput"] = {"mode": "disabled"}
        media = channel["media"]
        for key in ("AudioOutput", "AudioDecoder"):
            media.pop(key, None)
            for profile in media["MediaProfiles"]:
                profile.pop(key, None)
        metadata = media["Metadata"][0]
        metadata["Filters"] = [{
            "Kind": "TopicExpression", "Dialect": CONCRETE_SET, "Expression": "std:RuleEngine//.",
            "Namespaces": {"std": TOPICS},
        }]
        media["MediaProfiles"][0]["Metadata"] = metadata["token"]
    file.write_text(json.dumps(topology))
    file = configs / "event.config"
    settings = json.loads(file.read_text())
    settings.pop("CustomDetectors", None)  # Legacy file.
    for section in settings.values():
        if isinstance(section, dict) and "EventGenerationTimeout" in section:
            section["EventGenerationTimeout"] = 1
    settings["GetEventProperties"]["ReadResponseFromFile"] = static
    file.write_text(json.dumps(settings))
    if static:
        (configs / settings["GetEventProperties"]["ResponseFilePath"]).write_text(f"""
<s:Envelope xmlns:s="{S}" xmlns:events="{E}" xmlns:n="{W}"
    xmlns:w="{WSTOP}" xmlns:other="{TOPICS}" xmlns:custom="urn:existing" xmlns:tt="{T}" xmlns:xs="{XSD}"
    xmlns:existing="{CUSTOM}">
  <s:Body><events:GetEventPropertiesResponse>
    <events:TopicNamespaceLocation>http://www.onvif.org/ver10/topics/topicns.xml</events:TopicNamespaceLocation>
    <n:FixedTopicSet>true</n:FixedTopicSet>
    <w:TopicSet>
      <other:RuleEngine>
        <CellMotionDetector><Motion w:topic="true"><tt:MessageDescription IsProperty="true"/></Motion></CellMotionDetector>
        <Final final="true"/>
        <Alarm.test w:topic="true"><tt:MessageDescription IsProperty="false"><tt:Data>
          <tt:SimpleItemDescription Name="Original" Type="xs:string"/>
        </tt:Data></tt:MessageDescription></Alarm.test>
      </other:RuleEngine>
      <custom:Unrelated/>
      <existing:Fixture><Active w:topic="true"><tt:MessageDescription IsProperty="false"/></Active></existing:Fixture>
    </w:TopicSet>
    <events:MessageContentSchemaLocation>http://www.onvif.org/ver10/schema/onvif.xsd</events:MessageContentSchemaLocation>
  </events:GetEventPropertiesResponse></s:Body>
</s:Envelope>
""")


def expanded(element, value):
    prefix, local = value.split(":")
    return element.nsmap[prefix], local


def subscribe(expression, *, subtree=False, reject=False):
    body = (f'<e:Filter xmlns:w="{W}"><w:TopicExpression xmlns:std="{TOPICS}" xmlns:lab="{CUSTOM}" '
            f'Dialect="{CONCRETE_SET if subtree else CONCRETE}">{escape(expression)}</w:TopicExpression></e:Filter>')
    result = call(ENDPOINT, "CreatePullPointSubscription", body, expected=500 if reject else 200)
    if reject:
        assert result.find(f".//{{{W}}}TopicNotSupportedFault") is not None
        return None
    return result.findtext(f".//{{{A}}}Address")


def pull_events(url, schema=None, timeout="PT0.3S"):
    document = call(url, "PullMessages", f"<e:Timeout>{timeout}</e:Timeout><e:MessageLimit>100</e:MessageLimit>",
                    parse=etree.fromstring)
    payload = document.find(f"{{{S}}}Body")[0]
    if schema:
        schema.validate(payload)
    return payload.findall(f"{{{W}}}NotificationMessage")


def check_message(message, topic, *, validate, expected_text=TEXT):
    if validate:
        validate(message.find(f".//{{{T}}}Message"))
    assert message.findtext(f"{{{W}}}Topic") == topic
    content = message.find(f".//{{{T}}}Message")
    assert content.get("UtcTime") and content.get("PropertyOperation") is None
    actual = {}
    for item in content.findall(f".//{{{T}}}SimpleItem"):
        uri, name = expanded(item, item.get("Name"))
        assert uri == CUSTOM
        actual[name] = item.get("Value")
    assert actual == {"Location": "Lab", "Camera": "Channel0", "Text": expected_text, "Count": "-2147483648",
                      "Ratio": "1.2345678901234567", "Alarm": "true"}, actual
    return content.get("UtcTime")


def assert_fields(node, validate=None):
    expected = {"Location": (XSD, "string"), "Camera": (XSD, "string"), "Text": (XSD, "string"),
                "Count": (XSD, "int"), "Ratio": (XSD, "double"), "Alarm": (XSD, "boolean")}
    assert node.get(f"{{{WSTOP}}}topic") == "true"
    description = node.find(f"{{{T}}}MessageDescription")
    if validate:
        validate(description, namespaces={prefix or "": uri for prefix, uri in description.nsmap.items()})
    assert description.get("IsProperty") == "false"
    actual = {}
    for field in description.findall(f".//{{{T}}}SimpleItemDescription"):
        uri, name = expanded(field, field.get("Name"))
        assert uri == CUSTOM
        actual[name] = expanded(field, field.get("Type"))
    assert actual == expected


def discover(schema):
    body = call(ENDPOINT, "GetEventProperties", parse=etree.fromstring).find(f"{{{S}}}Body")[0]
    if schema:
        schema.validate(body)
    assert body.findtext(f"{{{W}}}FixedTopicSet") == "false"
    location = body.findall(f"{{{E}}}TopicNamespaceLocation")[-1].text
    with urllib.request.urlopen(location, timeout=5) as response:
        assert response.headers.get_content_type() == "application/xml"
        definition_xml = etree.fromstring(response.read())
    if schema:
        schema.validate(definition_xml)
    assert definition_xml.get("targetNamespace") == CUSTOM
    return body.find(f"{{{WSTOP}}}TopicSet"), definition_xml


def unauthenticated_checks():
    for payload in (None, b'{"action":"custom_run","id":"primary"}'):
        request = urllib.request.Request(DETECTORS, payload,
                                         {"Content-Type": "application/json", "X-ONVIF-Admin": "detectors"})
        try:
            urllib.request.urlopen(request, timeout=5)
        except urllib.error.HTTPError as error:
            assert error.code == 401
        else:
            raise AssertionError("Detector API accepted a request without an administrator session")


def click_element(browser, element):
    browser.execute_script("arguments[0].scrollIntoView({block:'center', behavior:'instant'})", element)
    element.click()


def browser_click(browser, text):
    click_element(browser, browser.find_element("xpath", f'//button[normalize-space(.)="{text}"]'))


def browser_control(browser, path):
    return browser.find_element("css selector", f'#detector-settings [data-validation-path="{path}"]')


def browser_fill(browser, control, value):
    browser.execute_script("arguments[0].value=arguments[1]; arguments[0].dispatchEvent(new Event('input'))",
                           control, value)


def browser_wait_for_editor(browser):
    from selenium.webdriver.support.ui import WebDriverWait

    WebDriverWait(browser, 15).until(lambda b: b.execute_script(
        "const settings = document.getElementById('detector-settings');"
        "return !settings.inert && !!settings.querySelector('form');"
    ))


def browser_create(browser, value):
    from selenium.webdriver.common.by import By
    from selenium.webdriver.support import expected_conditions as EC
    from selenium.webdriver.support.ui import Select, WebDriverWait

    ready = WebDriverWait(browser, 15)
    click = lambda text: browser_click(browser, text)
    control = lambda path: browser_control(browser, path)
    fill = lambda element, value: browser_fill(browser, element, value)

    click("Create custom detector")
    fill(control("Name"), value["Name"])
    Select(control("Parent topic")).select_by_value("tns1:RuleEngine")
    Select(control("Parent topic entry")).select_by_value("manual")
    fill(control("ParentTopic"), value["ParentTopic"])
    fill(control("EventName"), value["EventName"])
    assert browser.find_element(By.CSS_SELECTOR, "output[aria-label='Resolved topic']").text == \
        "tns1:RuleEngine/custom:" + value["EventName"]
    fill(control("EventGenerationTimeout"), "1")
    click("Add source field")
    fill(control("Source/0/Name"), "Location")
    fill(control("Value"), "Lab")
    click("Add source field")
    fill(control("Source/1/Name"), "Camera")
    Select(browser.find_elements(
        By.CSS_SELECTOR, '#detector-settings [data-validation-path="Source kind"]')[-1]).select_by_value("channel")
    Select(control("Source identity")).select_by_value(json.dumps(["Channel0", "", ""], separators=(",", ":")))
    for index, field in enumerate(value["Data"]):
        click("Add data field")
        fill(control(f"Data/{index}/Name"), field["Name"])
        row = lambda: browser.find_elements(By.CSS_SELECTOR, "#detector-settings fieldset")[-1]
        picker = lambda path: row().find_element(By.CSS_SELECTOR, f'[data-validation-path="{path}"]')
        Select(picker("Type")).select_by_value(field["Type"])
        if field["Mode"] != "fixed":
            Select(picker("Value mode")).select_by_value(field["Mode"])
        if field["Mode"] == "fixed":
            # Browsers normalize textarea line endings. The form still exercises
            # literal newlines and tabs. The API separately checks CR round trips.
            fill(picker("Value"), field["Value"].replace("\r", ""))
        elif field["Mode"] == "range":
            fill(picker("Minimum"), field["Min"])
            fill(picker("Maximum"), field["Max"])
        else:
            Select(picker("Allowed value")).select_by_value("true")

    fill(control("EventName"), "Invalid name")
    click("Save changes")
    popup = browser.find_element(By.ID, "config-error-dialog")
    ready.until(lambda _: popup.is_displayed())
    assert "/EventName" in popup.text
    popup.find_element(By.TAG_NAME, "button").click()
    draft_name = control("EventName")
    assert draft_name.get_property("value") == "Invalid name"
    browser_click(browser, "Refresh detectors")
    ready.until(EC.staleness_of(draft_name))
    assert control("EventName").get_property("value") == "Invalid name"
    fill(control("EventName"), value["EventName"])
    click("Save changes")
    ready.until(lambda _: api()["custom_detectors"])
    established = api()["custom_detectors"][0]["definition"]
    ready.until(lambda _: browser.find_elements(By.XPATH, '//button[normalize-space(.)="Run custom detector once"]'))
    return established["Id"]


def exercise(process, configs, static, contract, browser=None):
    if contract:
        sys.path.insert(0, str(ROOT / "experiments/rtsp_metadata"))
        from contract import checked_imports, load_schema, load_service_schema
        from xmlschema import XMLSchema11

        events_schema = load_service_schema(contract, "wsdl/ver10/events/wsdl/event.wsdl", "26.06")
        metadata_schema = load_schema(contract, release="26.06")
        onvif_types = XMLSchema11(str(contract / "specs/wsdl/ver10/schema/onvif.xsd"),
                                  uri_mapper={url: str(path) for url, path in checked_imports(contract).items()},
                                  allow="local", use_fallback=False)
        validate = onvif_types.validate
        validate_description = onvif_types.types["MessageDescription"].validate
    else:
        events_schema = metadata_schema = validate = validate_description = None
    wait(process, api)
    unauthenticated_checks()
    check_filter_faults(ENDPOINT)
    events_file = configs / "event.config"
    paths = [stream_path("127.0.0.1", 8080, channel) for channel in ("ProfileToken0", "ProfileToken0_1")]
    original, definition_xml = discover(events_schema)
    assert not len(definition_xml)
    original_branch = original.find(f"{{{TOPICS}}}RuleEngine")
    assert original_branch is not None
    no_topic = "std:RuleEngine/lab:Alarm.test"
    subscribe(no_topic, reject=True)
    value = definition("other:RuleEngine" if static else "tns1:RuleEngine")
    revision = api()["event_revision"]
    exact = subtree = None
    try:
        subtree = subscribe("std:RuleEngine//.", subtree=True)
        for parent in ("unknown:RuleEngine", "tns1:NoSuchBranch", "tns1:RuleEngine//*",
                       "tns1:RuleEngine/tns1:Branch", "custom:Lab/tns1:RuleEngine"):
            assert change("create", "bad", dict(value, ParentTopic=parent), expected=422)["validation_errors"]
        if static:
            change("create", "bad", dict(value, ParentTopic="other:RuleEngine/Final"), expected=422)
            change("create", "bad", dict(value, ParentTopic="existing:Fixture", EventName="Active"), expected=422)
            change("create", "bad", dict(value, EventName="Fixture"), expected=422)
        if browser:
            from admin_session import browser_login
            browser_login(browser, destination="detectors")
            from selenium.webdriver.support.ui import WebDriverWait
            WebDriverWait(browser, 15).until(lambda b: "Create custom detector" in b.find_element("id", "detector-catalog").text)
            primary = browser_create(browser, value)
            value = api()["custom_detectors"][0]["definition"]
        else:
            primary = "primary"
            change("create", primary, value)
        topic = "tns1:RuleEngine/custom:Alarm.test"
        committed = events_file.read_bytes()
        assert change("update", primary, dict(value, Name="Stale"), revision=revision, expected=409)["error"] == "SettingsChanged"
        invalid = deepcopy(value)
        invalid["Data"][1]["Max"] = "-2147483649"
        assert change("update", primary, invalid, expected=422)["validation_errors"][0]["path"].endswith("/Max")
        invalid = deepcopy(value)
        invalid["Data"][0]["Value"] = ["Not text"]
        change("update", primary, invalid, expected=422)
        change("create", "duplicate", value, expected=422)
        change("create", "root_collision", definition("Alarm.test"), expected=422)
        assert events_file.read_bytes() == committed

        # Disallow both the atomic temporary-file creation and replacement.
        original_mode = configs.stat().st_mode & 0o777
        configs.chmod(0o555)
        try:
            assert change("update", primary, dict(value, Name="Failed write"), expected=507)["error"] == "ConfigurationWriteFailed"
        finally:
            configs.chmod(original_mode)
        assert events_file.read_bytes() == committed
        events_file.write_bytes(committed + b"\n")
        assert change("update", primary, dict(value, Name="External edit"), expected=409)["error"] == "ConfigFileChanged"
        assert events_file.read_bytes() == committed + b"\n"
        events_file.write_bytes(committed)

        topics, namespace_xml = discover(events_schema)
        branch = topics.find(f"{{{TOPICS}}}RuleEngine")
        assert_fields(branch.find(f"{{{CUSTOM}}}Alarm.test"), validate_description)
        if static:
            assert branch.find("Alarm.test").find(f".//{{{T}}}SimpleItemDescription").get("Name") == "Original"
            assert topics.find("{urn:existing}Unrelated") is not None
        root = namespace_xml.find(f"{{{WSTOP}}}Topic")
        assert root.get("name") == "Alarm.test" and root.get("parent") == "tns1:RuleEngine"
        exact = subscribe(no_topic)
        assert not pull_events(exact, events_schema)
        call(exact, "SetSynchronizationPoint")
        assert not pull_events(exact, events_schema)

        with ExitStack() as stack:
            receivers = [Receiver("127.0.0.1", 8554, path, "tcp",
                                  validate=(lambda raw: metadata_schema.assertValid(etree.fromstring(raw))) if metadata_schema else None)
                         for path in paths]
            for receiver in receivers:
                stack.callback(receiver.close)
                receiver.document(initialized=True)
            cursor = journal(limit=20)["cursor"]
            if browser:
                browser_click(browser, "Run custom detector once")
                WebDriverWait(browser, 15).until(lambda b: "Custom event published" in b.find_element("id", "detector-message").text)
            else:
                change("run", primary)
            message, = pull_events(exact, events_schema)
            timestamp = check_message(message, topic, validate=validate, expected_text=value["Data"][0]["Value"])
            assert any(item["source"] == topic for item in journal(after=cursor, limit=100)["entries"])
            assert any(item.findtext(f"{{{W}}}Topic") == topic for item in pull_events(subtree, events_schema))
            for _ in range(10):
                items = receivers[0].document().findall(f".//{{{W}}}NotificationMessage")
                matching = [item for item in items if item.findtext(f"{{{W}}}Topic") == topic]
                if matching:
                    assert matching[0].find(f".//{{{T}}}Message").get("UtcTime") == timestamp
                    break
            else:
                raise AssertionError("Custom event did not reach its channel's RTSP metadata")
            for _ in range(3):
                other = receivers[1].document(changed=True)
                assert all(item.findtext(f"{{{W}}}Topic") != topic
                           for item in other.findall(f".//{{{W}}}NotificationMessage"))
        assert not pull_events(exact, events_schema)

        value.update(EventName="Renamed", AutoGenerateEvents=True)
        if browser:
            browser_fill(browser, browser_control(browser, "EventName"), "Renamed")
            click_element(browser, browser_control(browser, "AutoGenerateEvents"))
            browser_click(browser, "Save changes")
            WebDriverWait(browser, 15).until(lambda _: api()["custom_detectors"][0]["topic"].endswith(":Renamed"))
            browser_wait_for_editor(browser)
        else:
            change("update", primary, value)
        subscribe(no_topic, reject=True)
        new_topic = "tns1:RuleEngine/custom:Renamed"
        deadline = time.monotonic() + 8
        while not any(item.findtext(f"{{{W}}}Topic") == new_topic for item in pull_events(subtree, events_schema)):
            assert time.monotonic() < deadline, "Existing subtree did not receive automatic event after rename"
        assert not pull_events(exact, events_schema)
        new_exact = subscribe("std:RuleEngine/lab:Renamed")
        try:
            auto_message, = pull_events(new_exact, events_schema, "PT2S")
            check_message(auto_message, new_topic, validate=validate, expected_text=value["Data"][0]["Value"])
            other = definition("Lab/Bench", "Other")
            other["AutoGenerateEvents"] = True
            change("create", "other", other)
            independent = subscribe("lab:Lab/Bench/Other")
            try:
                assert pull_events(independent, events_schema, "PT2S")
                value.update(EventGenerationTimeout="5")
                change("update", primary, value)
                pull_events(new_exact, events_schema)
                assert not pull_events(new_exact, events_schema, "PT1.1S")
                value["Enabled"] = False
                if browser:
                    from selenium.webdriver.support import expected_conditions as EC
                    before = browser_control(browser, "Enabled")
                    browser_click(browser, "Refresh detectors")
                    WebDriverWait(browser, 15).until(EC.staleness_of(before))
                    browser_wait_for_editor(browser)
                    click_element(browser, browser_control(browser, "Enabled"))
                    browser_click(browser, "Save changes")
                    WebDriverWait(browser, 15).until(lambda _: not api()["custom_detectors"][0]["enabled"])
                    browser_wait_for_editor(browser)
                else:
                    change("update", primary, value)
                change("run", primary, expected=409)
                assert not pull_events(new_exact, events_schema, "PT1.1S")
                assert pull_events(independent, events_schema, "PT2S")
                change("delete", "other")
                subscribe("lab:Lab/Bench/Other", reject=True)
            finally:
                call(independent, "Unsubscribe")
        finally:
            call(new_exact, "Unsubscribe")
    finally:
        for subscription in (exact, subtree):
            if subscription:
                call(subscription, "Unsubscribe")

    catalog = api()
    config = catalog["configurations"][0]
    rule = deepcopy(config["templates"][0])
    rule["Name"] = "Custom detector source"
    api(command=dict(action="create", configuration=config["token"], name=rule["Name"], rule=rule))
    choice = next(choice for choice in api()["custom_sources"] if choice["Kind"] == "rule" and choice["Value"] == rule["Name"])
    binding = {key: value for key, value in choice.items() if key != "label"}
    binding["Name"] = "Rule"
    rule_detector = definition("Lab", "Bound")
    rule_detector["Name"] = "Missing source"
    rule_detector["Source"] = [binding]
    rule_detector["AutoGenerateEvents"] = True
    change("create", "bound", rule_detector)
    bound = subscribe("lab:Lab/Bound")
    try:
        change("run", "bound")
        messages = pull_events(bound, events_schema, "PT1S")
        assert messages
        for item in messages:
            assert item.find(f".//{{{T}}}Source/{{{T}}}SimpleItem").get("Value") == rule["Name"]
        soap("127.0.0.1", 8080, "analytics", ANALYTICS, "DeleteRules",
             f'<t:ConfigurationToken>{config["token"]}</t:ConfigurationToken><t:RuleName>{rule["Name"]}</t:RuleName>')
        assert change("run", "bound", expected=422)["validation_errors"]
        issue, = next(item for item in api()["custom_detectors"]
                      if item["definition"]["Id"] == "bound")["validation_errors"]
        assert issue["path"].endswith("/Source/0/Value")
        if browser:
            browser_click(browser, "Refresh detectors")
            WebDriverWait(browser, 15).until(lambda b: b.find_element(
                "css selector", '#detector-catalog button[aria-label="Missing source: enabled"]'))
            click_element(browser, browser.find_element(
                "css selector", '#detector-catalog button[aria-label="Missing source: enabled"]'))
            WebDriverWait(browser, 15).until(lambda b: "This source is unavailable" in b.find_element("id", "detector-settings").text)
            assert not browser.find_element("css selector", "#detector-settings .manual-generate").is_enabled()
        pull_events(bound, events_schema)
        assert not pull_events(bound, events_schema, "PT1.2S")
    finally:
        call(bound, "Unsubscribe")

    print(f"PASS {'configured-file' if static else 'generated'} discovery, typed publication, live filters and metadata routing", flush=True)
    return primary, revision


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    parser.add_argument("--contract", type=Path)
    parser.add_argument("--browser", action="store_true")
    args = parser.parse_args()
    env = dict(os.environ, ONVIF_ADVERTISED_IPV4="127.0.0.1", ONVIF_DISCOVERY_INTERFACE_IPV4="127.0.0.1")
    for static in (False, True):
        with tempfile.TemporaryDirectory(prefix="onvif-custom-detector-") as directory, ExitStack() as stack:
            configs = Path(directory) / "configs"
            configure(configs, static)
            log = stack.enter_context((Path(directory) / "server.log").open("w+"))
            browser = None
            if args.browser:
                from selenium import webdriver
                from selenium.webdriver.chrome.service import Service

                options = webdriver.ChromeOptions()
                for option in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--window-size=1440,1000"):
                    options.add_argument(option)
                options.set_capability("goog:loggingPrefs", {"browser": "ALL"})
                browser = webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options)
                stack.callback(browser.quit)
                browser.execute_cdp_cmd("Emulation.setEmulatedMedia", {
                    "features": [{"name": "prefers-reduced-motion", "value": "reduce"}],
                })
            process = subprocess.Popen([str(args.binary.resolve()), str(configs)], env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                primary, initial_revision = exercise(process, configs, static, args.contract, browser)
                process.terminate()
                process.wait(timeout=15)
                process = subprocess.Popen([str(args.binary.resolve()), str(configs)], env=env, stdout=log, stderr=subprocess.STDOUT)
                catalog = wait(process, api)
                items = {item["definition"]["Id"]: item for item in catalog["custom_detectors"]}
                assert items[primary]["topic"].endswith(":Renamed") and not items[primary]["enabled"]
                assert items["bound"]["validation_errors"]
                assert change("delete", primary, revision=initial_revision, expected=409)["error"] == "SettingsChanged"
                if browser:
                    from admin_session import browser_login
                    from selenium.webdriver.support.ui import WebDriverWait
                    browser_login(browser, destination="detectors")
                    select = 'button[aria-label="Lab alarm: disabled"]'
                    click_element(browser, WebDriverWait(browser, 15).until(
                        lambda b: b.find_element("css selector", select)))
                    browser_click(browser, "Delete custom detector")
                    browser.switch_to.alert.accept()
                    WebDriverWait(browser, 15).until(
                        lambda _: all(item["definition"]["Id"] != primary for item in api()["custom_detectors"]))
                else:
                    change("delete", primary)
                change("delete", "bound")
                assert not api()["custom_detectors"]
                subscribe("std:RuleEngine/lab:Renamed", reject=True)
                print("PASS restart, persisted unavailable binding and deletion", flush=True)
            except Exception:
                if browser:
                    print(browser.execute_script(
                        "return ['detector-selected-title', 'detector-message', 'detector-settings']"
                        ".map(id => document.getElementById(id)?.innerText);"), file=sys.stderr)
                    print(browser.get_log("browser"), file=sys.stderr)
                log.seek(0)
                print(log.read()[-12000:], file=sys.stderr)
                raise
            finally:
                if process.poll() is None:
                    process.terminate()
                    process.wait(timeout=15)


if __name__ == "__main__":
    main()
