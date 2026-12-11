#!/usr/bin/env python3
"""Chromium acceptance for administrator sign-in, protected APIs, logout and restart."""
import argparse
import http.client
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from urllib.parse import urlencode

from selenium import webdriver
from selenium.common.exceptions import StaleElementReferenceException
from selenium.webdriver.common.action_chains import ActionChains
from selenium.webdriver.common.keys import Keys
from selenium.webdriver.common.actions.wheel_input import ScrollOrigin
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.support.ui import Select, WebDriverWait
from config_validation_smoke import wait
from admin_session import navigate_sidebar, sidebar_link
from ptz_smoke import ptz, vector
from device_io_smoke import set_relay

ADMIN = "http://127.0.0.1:8080/admin/"
PAGES = {
    "": "overview", "configuration": "configuration", "channels": "channels",
    "network": "network", "users": "users", "recordings": "recordings",
    "ptz": "ptz", "io": "io", "detectors": "detectors", "journal": "journal", "system": "system",
}


def check_page(browser, ready, slug):
    ready.until(lambda driver: driver.current_url == ADMIN + slug)
    assert [section.get_attribute("id") for section in browser.find_elements("css selector", "main > section")] == [PAGES[slug]]
    assert browser.find_element("css selector", "main h1").is_displayed()
    active, = browser.find_elements("css selector", '.nav-link[aria-current="page"]')
    assert active.get_attribute("href") == ADMIN + slug
    ready.until(lambda driver: driver.find_element("id", "connection-label").text == "Online")
    assert browser.find_element("id", "sign-out").is_enabled()


def check_status_rendering(browser, ready):
    for slug in PAGES:
        browser.get(ADMIN + slug)
        check_page(browser, ready, slug)
        if slug == "":
            assert "Process" in browser.find_element("id", "process").text
            assert browser.find_element("id", "network-summary").find_elements("tag name", "dd")
            assert browser.find_element("id", "device-summary").find_elements("tag name", "dd")
        elif slug == "configuration":
            assert browser.find_element("id", "profiles-body").find_elements("css selector", "td .subline")
            assert browser.find_element("id", "services-body").find_elements("css selector", "td.endpoint")
            assert browser.find_element("css selector", '#settings details[data-section="application"]').get_property("open")
        elif slug == "network":
            assert [item.get_attribute("data-section") for item in browser.find_elements(
                "css selector", "#network-active-settings details")] == ["network", "discovery", "events"]
        elif slug == "users":
            assert browser.find_element("id", "authentication-active").text == "Active scheme: none"


def request_count(browser, endpoint):
    return browser.execute_script(
        "return performance.getEntriesByType('resource').filter(entry => new URL(entry.name).pathname === arguments[0]).length",
        "/admin/api/" + endpoint)


def check_page_activity(browser, ready):
    browser.get(ADMIN + "recordings")
    check_page(browser, ready, "recordings")

    def recording_action(driver, title):
        button = driver.find_element("css selector", "#recordings-jobs button")
        return button if button.text == title and button.is_enabled() else False

    ready.until(lambda driver: recording_action(driver, "Start")).click()
    ready.until(lambda driver: recording_action(driver, "Stop")).click()
    ready.until(lambda driver: recording_action(driver, "Start"))

    for source, destination in (("journal", "recordings"), ("detectors", "")):
        browser.get(ADMIN + source)
        check_page(browser, ready, source)
        ready.until(lambda driver: request_count(driver, source) >= 2)
        sidebar_link(browser, destination).click()
        check_page(browser, ready, destination)
        ready.until(lambda driver: request_count(driver, "status") >= 2)
        assert request_count(browser, source) == 0


def check_ptz(browser, ready):
    browser.get(ADMIN + "ptz")
    check_page(browser, ready, "ptz")

    def by_id(name):
        return browser.find_element("id", "ptz-" + name)

    def click(control):
        browser.execute_script("arguments[0].scrollIntoView({block: 'center', behavior: 'instant'})", control)
        control.click()

    ready.until(lambda _: by_id("view").is_displayed())
    assert browser.find_elements("css selector", 'script[src="/admin/ptz.js"]')

    capture = by_id("capture")
    capture.find_element("name", "name").send_keys("Browser preset")
    click(capture.find_element("css selector", "button"))
    ready.until(lambda _: by_id("message").text == "Preset captured.")
    ready.until(lambda _: by_id("presets").find_element("css selector", "input").get_property("value") == "Browser preset")

    click(by_id("new-tour"))
    editor = by_id("editor")
    editor.find_element("name", "name").send_keys("Browser draft")
    spots = by_id("spots")
    first = spots.find_element("tag name", "li")
    Select(first.find_element("name", "target")).select_by_value("position")
    click(editor.find_element("css selector", 'button[type="submit"]'))
    ready.until(lambda _: "explicit position" in by_id("message").text)
    assert editor.find_element("name", "name").get_property("value") == "Browser draft"
    assert by_id("draft-status").text == "Unsaved tour edits"

    browser.execute_script("window.ptzConfirmations = 0; window.confirm = () => { window.ptzConfirmations++; return false; }")
    initial_profile = by_id("profile").get_property("value")
    Select(by_id("profile")).select_by_index(2)
    assert by_id("profile").get_property("value") == initial_profile
    assert browser.execute_script("return window.ptzConfirmations") == 1
    navigate_sidebar(browser, "detectors", accept=False)
    assert browser.current_url == ADMIN + "ptz"
    assert editor.find_element("name", "name").get_property("value") == "Browser draft"

    ptz("ContinuousMove", arguments=vector("Velocity", (.2, 0), .1))
    ready.until(lambda _: "Moving" in by_id("motion").text)
    assert editor.find_element("name", "name").get_property("value") == "Browser draft"
    ptz("Stop")
    first.find_element("name", "position-pan").send_keys(".75")
    first.find_element("name", "position-tilt").send_keys(".5")
    first.find_element("name", "stay").send_keys("2")
    click(by_id("add-spot"))
    second = spots.find_elements("tag name", "li")[1]
    Select(second.find_element("name", "preset")).select_by_index(1)
    click(next(button for button in second.find_elements("tag name", "button") if button.text == "Move up"))
    assert [row.find_element("name", "target").get_property("value")
            for row in spots.find_elements("tag name", "li")] == ["preset", "position"]
    click(editor.find_element("css selector", 'button[type="submit"]'))
    ready.until(lambda _: by_id("message").text == "Tour saved.")
    ready.until(lambda _: "Browser draft" in by_id("tours").text)

    Select(by_id("command")).select_by_value("tt:WashingProcedure|On")
    click(by_id("auxiliary").find_element("css selector", "button"))
    ready.until(lambda _: by_id("message").text == "Accepted tt:WashingProcedure|On.")
    ready.until(lambda _: "Running" in by_id("accessories").text)
    ready.until(lambda _: "Idle" in by_id("accessories").text)
    assert "tt:WashingProcedure|On" in by_id("accessories").text

    switch_time = browser.execute_script("""
        performance.clearResourceTimings();
        const started = performance.now();
        arguments[0].selectedIndex = 2;
        arguments[0].dispatchEvent(new Event('change'));
        return started;
    """, by_id("profile"))
    ready.until(lambda _: "No saved tours for this profile" in by_id("tours").text)
    ready.until(lambda driver: request_count(driver, "ptz") >= 2)
    assert browser.execute_script("""
        const requests = performance.getEntriesByType('resource')
            .filter(entry => entry.startTime >= arguments[1])
            .map(entry => new URL(entry.name))
            .filter(url => url.pathname === '/admin/api/ptz');
        return requests.length > 0 && requests.every(url => url.searchParams.get('profile') === arguments[0]);
    """, by_id("profile").get_property("value"), switch_time)

    browser.execute_script("""
        const original = window.adminFetch;
        window.adminFetch = (url, options) => url.startsWith('/admin/api/ptz?')
            ? Promise.reject(new Error('Simulated refresh failure')) : original(url, options);
    """)
    ready.until(lambda _: by_id("freshness").text.startswith("Stale sample"))
    navigate_sidebar(browser, "detectors")
    check_page(browser, ready, "detectors")
    ready.until(lambda driver: request_count(driver, "status") >= 2)
    assert request_count(browser, "ptz") == 0


def check_io(browser, ready):
    browser.get(ADMIN + "io")
    check_page(browser, ready, "io")
    first = ".io-links input"
    selector = "#io-inputs .io-state"
    relay_state = "#io-relays .io-state"
    wiring = lambda driver: driver.find_elements("css selector", first)
    ready.until(lambda driver: len(wiring(driver)) == 2 and
                driver.find_element("css selector", relay_state).text.startswith("Open"))
    assert "Open" in browser.find_element("css selector", relay_state).text

    def request_count():
        return browser.execute_script("return performance.getEntriesByName(location.origin + '/admin/api/io/status').length")

    wiring(browser)[0].click()
    before = request_count()
    navigate_sidebar(browser, "detectors", accept=False)
    assert browser.current_url == ADMIN + "io" and wiring(browser)[0].is_selected()
    ready.until(lambda _: request_count() > before)
    before = request_count()
    ready.until(lambda _: request_count() > before)
    assert wiring(browser)[0].is_selected()

    browser.find_element("id", "io-save").click()
    ready.until(lambda driver: "settings saved" in driver.find_element("id", "io-message").text)
    sidebar_link(browser, "detectors").click()
    check_page(browser, ready, "detectors")
    assert request_count() == 0
    assert "DigitalInputsAlarm" not in browser.page_source
    sidebar_link(browser, "io").click()
    check_page(browser, ready, "io")
    ready.until(lambda driver: wiring(driver) and wiring(driver)[0].is_selected())
    relay = "relay_output2"
    set_relay("127.0.0.1", 8080, relay, True)
    ready.until(lambda driver: driver.find_element("css selector", relay_state).text.startswith("Closed"))
    assert browser.find_elements("css selector", selector)[0].text == "Active"
    set_relay("127.0.0.1", 8080, relay, False, io=False)
    ready.until(lambda driver: driver.find_element("css selector", relay_state).text.startswith("Open"))
    assert browser.find_elements("css selector", selector)[0].text == "Inactive"

    pulse = browser.find_elements("css selector", "#io-inputs button")[0]
    pulse.click()
    ready.until(lambda driver: driver.find_elements("css selector", selector)[0].text == "Active")
    ready.until(lambda driver: driver.find_elements("css selector", selector)[0].text == "Inactive")
    assert browser.current_url == ADMIN + "io"

    wiring(browser)[1].click()
    command = """const response = await fetch('/admin/api/io', {method: 'POST',
      headers: {'Content-Type': 'application/json', 'X-ONVIF-Admin': 'io'},
      body: JSON.stringify({action: 'save', revision: '1', pendingInputs: 2, pendingRelays: 1,
        simulation: {enabled: false, automatic: false, interval: 30}, relays: [{token: 'relay_output2', inputs: []}]})});
      arguments[0](response.status);"""
    assert browser.execute_async_script(command) == 200
    browser.find_element("id", "io-save").click()
    ready.until(lambda driver: "changed since" in driver.find_element("id", "io-message").text)
    assert wiring(browser)[1].is_selected()
    navigate_sidebar(browser, "", accept=True)
    check_page(browser, ready, "")


def check_sidebar(browser, ready):
    for width, height in ((1440, 1000), (390, 844)):
        browser.set_window_size(width, height)
        for slug in PAGES:
            browser.get(ADMIN + slug)
            check_page(browser, ready, slug)
        for slug in PAGES:
            sidebar_link(browser, slug).click()
            check_page(browser, ready, slug)
            assert browser.execute_script("return document.documentElement.scrollWidth <= innerWidth")
        browser.refresh()
        check_page(browser, ready, "system")
        browser.back()
        check_page(browser, ready, "journal")
        browser.forward()
        check_page(browser, ready, "system")

        browser.get(ADMIN)
        ActionChains(browser).send_keys(Keys.TAB).perform()
        focus = browser.switch_to.active_element
        assert focus.get_attribute("href") == ADMIN + "#main"
        focus.send_keys(Keys.ENTER)
        ready.until(lambda driver: driver.switch_to.active_element.get_attribute("id") == "main")

        browser.get(ADMIN + "configuration")
        for _ in range(5):
            ActionChains(browser).send_keys(Keys.TAB).perform()
        focus = browser.switch_to.active_element
        assert focus.get_attribute("href") == ADMIN + "channels"
        focus.send_keys(Keys.ENTER)
        check_page(browser, ready, "channels")
    browser.set_window_size(1440, 1000)


def check_restart_short_window(browser, ready):
    browser.set_window_size(1280, 600)
    browser.get(ADMIN)
    check_page(browser, ready, "")
    system = sidebar_link(browser, "system")
    sidebar = browser.find_element("css selector", ".sidebar")
    ActionChains(browser).scroll_from_origin(ScrollOrigin.from_element(sidebar), 0, 1000).perform()
    ready.until(lambda driver: driver.execute_script("""
        const [sidebar, link] = arguments;
        const {x, y, width, height} = link.getBoundingClientRect();
        return sidebar.scrollTop > 0 && link.contains(document.elementFromPoint(x + width / 2, y + height / 2));
    """, sidebar, system))
    system.click()
    check_page(browser, ready, "system")
    restart = browser.find_element("id", "restart")
    ready.until(lambda _: restart.is_enabled())
    restart.click()
    dialog = browser.find_element("id", "restart-dialog")
    assert dialog.get_property("open")
    dialog.find_element("css selector", '[value="cancel"]').click()
    assert not dialog.get_property("open")
    browser.set_window_size(1440, 1000)


def run(binary, screenshots):
    root = Path(__file__).resolve().parents[1]
    screenshots.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="onvif-login-") as directory:
        configs = Path(directory) / "configs"
        shutil.copytree(root / "server_configs", configs)
        (configs / "recording_archive.json").unlink(missing_ok=True)
        (configs / "ptz_state.json").unlink(missing_ok=True)
        ptz_path = configs / "ptz.config"
        ptz_config = json.loads(ptz_path.read_text())
        ptz_config.pop("InitialState", None)
        ptz_path.write_text(json.dumps(ptz_config))
        common = json.loads((configs / "common.config").read_text())
        common["authentication"] = "none"
        common["rtsp_metadata"]["enabled"] = False
        channels = configs / "channels.config"
        topology = json.loads(channels.read_text())
        topology["channels"][0]["media"]["MediaProfiles"][0]["Metadata"] = ""
        channels.write_text(json.dumps(topology))
        common["recording"]["initialize_archive"] = False
        (configs / "common.config").write_text(json.dumps(common))
        (configs / "device_io_state.json").write_text(json.dumps({
            "Revision": 0, "PendingInputs": 2, "PendingRelays": 1, "NextToken": 3,
            "Simulation": {"Enabled": False, "AutoGenerateEvents": False, "EventGenerationTimeout": 30},
            "Inputs": [{"Token": f"digital_input{i}", "InitialState": False, "GenerateEvent": False} for i in range(2)],
            "Relays": [{"Token": "relay_output2", "Monostable": False, "DelayMilliseconds": 1000, "IdleClosed": False}]
        }))
        users = json.loads((configs / "users.config").read_text())
        users["users"].extend([
            {"login": "second-admin", "password": "second-secret", "type": "administrator", "enabled": True},
            {"login": "disabled-admin", "password": "secret", "type": "administrator", "enabled": False}])
        (configs / "users.config").write_text(json.dumps(users))
        with (Path(directory) / "server.log").open("w+") as log:
            def start():
                process = subprocess.Popen([str(binary.resolve()), str(configs)], stdout=log, stderr=subprocess.STDOUT)
                wait(process)
                return process
            process = start()
            options = webdriver.ChromeOptions()
            for argument in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--disable-background-networking", "--window-size=1440,1000"):
                options.add_argument(argument)
            browser = webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options)
            ready = WebDriverWait(browser, 20, ignored_exceptions=(StaleElementReferenceException,))
            try:
                browser.get("http://127.0.0.1:8080/admin/")
                assert browser.current_url.endswith("/admin/login")
                browser.save_screenshot(str(screenshots / "web-login-desktop.png"))
                browser.set_window_size(390, 844)
                assert browser.execute_script("return document.documentElement.scrollWidth <= innerWidth")
                browser.save_screenshot(str(screenshots / "web-login-mobile.png"))
                browser.set_window_size(1440, 1000)

                def login(username, password):
                    field = browser.find_element("id", "login-username")
                    field.clear(); field.send_keys(username)
                    browser.find_element("id", "login-password").send_keys(password)
                    browser.find_element("id", "login-submit").click()

                for username, password in (("a", "wrong"), ("o", "o1"), ("u", "u1"), ("disabled-admin", "secret")):
                    login(username, password)
                    ready.until(lambda driver: driver.find_element("id", "login-error").is_displayed() and
                                driver.find_element("id", "login-submit").is_enabled() and
                                driver.find_element("id", "login-password").get_property("value") == "")
                    assert browser.current_url.endswith("/admin/login")
                for username, password in (("a", "a1"), ("second-admin", "second-secret")):
                    login(username, password)
                    ready.until(lambda driver: driver.current_url.endswith("/admin/"))
                    ready.until(lambda driver: driver.find_element("id", "connection-label").text == "Online")
                    cookie = browser.get_cookie("onvif_admin_session")
                    assert cookie["httpOnly"] and cookie["sameSite"] == "Strict" and cookie["path"] == "/admin"
                    assert "onvif_admin_session" not in browser.execute_script("return document.cookie")
                    assert password not in browser.execute_script("return JSON.stringify(localStorage)")
                    if username == "a":
                        browser.set_window_size(390, 844)
                        assert browser.find_element("id", "sign-out").is_displayed()
                        assert browser.execute_script("return document.getElementById('sign-out').getBoundingClientRect().right <= innerWidth")
                        browser.find_element("id", "sign-out").click()
                        ready.until(lambda driver: driver.current_url.endswith("/admin/login"))
                        connection = http.client.HTTPConnection("127.0.0.1", 8080)
                        connection.request("GET", "/admin/api/configuration", headers={"Cookie": "onvif_admin_session=" + cookie["value"]})
                        response = connection.getresponse()
                        assert response.status == 401
                        response.read(); connection.close()
                        browser.set_window_size(1440, 1000)
                browser.save_screenshot(str(screenshots / "web-admin-signed-in.png"))
                check_status_rendering(browser, ready)
                check_page_activity(browser, ready)
                check_sidebar(browser, ready)
                check_restart_short_window(browser, ready)
                check_ptz(browser, ready)
                check_io(browser, ready)
                browser.get("http://127.0.0.1:8080/admin/#network")
                ready.until(lambda driver: driver.current_url.endswith("/admin/network"))
                browser.get("http://127.0.0.1:8080/admin/#unknown")
                assert browser.current_url.endswith("/admin/#unknown")
                assert browser.find_element("id", "overview").is_displayed()

                def sign_out():
                    browser.find_element("id", "sign-out").click()
                    ready.until(lambda driver: driver.current_url.endswith("/admin/login"))

                sign_out()
                browser.get("http://127.0.0.1:8080/admin/#network")
                assert browser.current_url.endswith("/admin/login#network")
                login("a", "a1")
                ready.until(lambda driver: driver.current_url.endswith("/admin/network"))
                sign_out()

                invalid_page = urlencode({"page": "https://example.invalid/"})
                browser.get(f"http://127.0.0.1:8080/admin/login?{invalid_page}")
                login("a", "a1")
                ready.until(lambda driver: driver.current_url.endswith("/admin/"))
                sign_out()

                browser.get(ADMIN + "ptz")
                assert browser.current_url.endswith("/admin/login?page=ptz")
                login("a", "a1")
                check_page(browser, ready, "ptz")
                sign_out()

                browser.get(ADMIN + "io")
                assert browser.current_url.endswith("/admin/login?page=io")
                login("a", "a1")
                check_page(browser, ready, "io")
                sign_out()

                browser.get("http://127.0.0.1:8080/admin/system")
                system_login = "/admin/login?page=system"
                assert browser.current_url.endswith(system_login)
                login("a", "a1")
                ready.until(lambda driver: driver.current_url.endswith("/admin/system"))
                # The existing page must return to sign-in when the session is lost after restart.
                process.terminate(); process.wait(timeout=5)
                process = start()
                ready.until(lambda driver: driver.current_url.endswith(system_login))
                login("a", "a1")
                ready.until(lambda driver: driver.current_url.endswith("/admin/system"))
                print("PASS Chromium: authentication and bookmarks, scoped status and polling, direct recording controls, "
                      "PTZ and I/O drafts and polling, live contacts and pulses, sidebar, reload, history and keyboard navigation")
            except BaseException:
                log.flush(); log.seek(0); print(log.read())
                raise
            finally:
                browser.quit()
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill(); process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    parser.add_argument("--screenshots", type=Path, default=Path("/tmp/web-login-preview"))
    args = parser.parse_args()
    run(args.binary, args.screenshots)
