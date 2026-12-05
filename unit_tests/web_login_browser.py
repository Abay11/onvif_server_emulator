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
from selenium.webdriver.common.action_chains import ActionChains
from selenium.webdriver.common.keys import Keys
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.support.ui import WebDriverWait
from config_validation_smoke import wait
from admin_session import sidebar_link

ADMIN = "http://127.0.0.1:8080/admin/"
PAGES = {
    "": "overview", "configuration": "configuration", "channels": "channels",
    "network": "network", "users": "users", "recordings": "recordings",
    "detectors": "detectors", "journal": "journal", "system": "system",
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


def run(binary, screenshots):
    root = Path(__file__).resolve().parents[1]
    screenshots.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="onvif-login-") as directory:
        configs = Path(directory) / "configs"
        shutil.copytree(root / "server_configs", configs)
        (configs / "recording_archive.json").unlink(missing_ok=True)
        common = json.loads((configs / "common.config").read_text())
        common["authentication"] = "none"
        common["rtsp_metadata"]["enabled"] = False
        channels = configs / "channels.config"
        topology = json.loads(channels.read_text())
        topology["channels"][0]["media"]["MediaProfiles"][0]["Metadata"] = ""
        channels.write_text(json.dumps(topology))
        common["recording"]["initialize_archive"] = False
        (configs / "common.config").write_text(json.dumps(common))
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
            ready = WebDriverWait(browser, 20)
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
                      "sidebar, reload, history and desktop/narrow keyboard navigation")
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
