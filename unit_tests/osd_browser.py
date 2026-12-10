"""Chromium acceptance for the Live video OSD editor."""

import json
from pathlib import Path
import tempfile

from selenium import webdriver
from selenium.common.exceptions import StaleElementReferenceException
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.common.keys import Keys
from selenium.webdriver.support import expected_conditions
from selenium.webdriver.support.ui import Select, WebDriverWait

from admin_session import browser_login, navigate_sidebar
from media2_osd_smoke import (ADMIN, OTHER, SOURCE, UNUSED, add_unused_source, admin_change, admin_source, configure,
                              osds, running, values)


def editor(browser):
    ready = WebDriverWait(browser, 20, ignored_exceptions=(StaleElementReferenceException,))
    find = lambda name: browser.find_element("id", name)
    field = lambda name: find("osd-" + name)

    def choose(name, value):
        Select(field(name)).select_by_value(value)

    def enter(element, value):
        element.send_keys(Keys.CONTROL, "a")
        element.send_keys(value)

    def save():
        field("save").click()
        ready.until(lambda _: field("status").text == "Overlay saved.")
        assert not field("form").is_displayed()

    def edit(token):
        browser.find_element("css selector", f'button[aria-label="Edit overlay {token}"]').click()

    def confirm(accept):
        alert = ready.until(expected_conditions.alert_is_present())
        alert.accept() if accept else alert.dismiss()

    browser_login(browser, destination="channels")
    ready.until(lambda _: field("add").is_enabled())
    assert len(Select(field("channel")).options) == 2
    assert "Main stream" in field("profiles").text and "Secondary stream" in field("profiles").text
    choose("source", UNUSED)
    ready.until(lambda _: "No active video profile" in field("profiles").text and field("add").is_enabled())
    assert "No overlays" in field("list").text
    choose("channel", "Channel1")
    ready.until(lambda _: field("source").get_property("value") == OTHER and field("add").is_enabled())
    choose("channel", "Channel0")
    ready.until(lambda _: field("source").get_property("value") == SOURCE and field("add").is_enabled())

    count = ready.until(lambda driver: driver.find_element("css selector", "#channels-editor input[type=number]"))
    enter(count, "3")
    browser.find_element("xpath", '//button[text()="Apply channel count"]').click()
    browser.find_element("css selector", '#channels-editor button[type="submit"]').click()
    ready.until(lambda _: find("channels-restart").is_displayed())
    browser.find_element("css selector", "#configuration-saved-dialog[open] button").click()
    field("refresh").click()
    ready.until(lambda _: field("add").is_enabled())
    assert len(Select(field("channel")).options) == 2
    enter(find("channels-editor").find_element("css selector", "input[type=number]"), "4")
    browser.find_element("xpath", '//button[text()="Apply channel count"]').click()
    ready.until(lambda _: "Unsaved changes" in find("channels-message").text)

    seeded = {row["token"] for row in admin_source()["overlays"]}
    field("add").click()
    choose("position", "Custom")
    enter(field("x"), "0.125")
    enter(field("y"), "-0.375")
    enter(field("text"), "Browser <overlay> & text")
    enter(field("foreground-red"), "123.625")
    enter(field("background-transparency"), "32")
    for dynamic in ("Channel", "Stream"):
        choose("field-choice", dynamic)
        browser.find_element("xpath", '//button[text()="Add field"]').click()
    browser.find_element("css selector", 'button[aria-label="Move up Stream"]').click()

    field("refresh").click()
    confirm(False)
    assert field("text").get_property("value") == "Browser <overlay> & text"
    choose("source", UNUSED)
    confirm(False)
    assert field("source").get_property("value") == SOURCE
    navigate_sidebar(browser, "network", accept=False)
    assert browser.current_url == ADMIN + "channels"
    assert field("text").get_property("value") == "Browser <overlay> & text"
    save()
    assert "Unsaved changes" in find("channels-message").text
    browser.find_element("xpath", '//button[text()="Cancel edits"]').click()

    added, = [row for row in admin_source()["overlays"] if row["token"] not in seeded]
    identifier = added["token"]
    assert added["x"] == .125 and added["y"] == -.375
    assert added["foreground"]["red"] == 123.625 and added["background"]["transparency"] == 32
    assert added["fields"] == ["Stream", "Channel"]
    assert values(osds(token=identifier)[0], "PlainText") == ["Browser <overlay> & text"]

    edit(identifier)
    assert field("foreground-red").get_property("value") == "123.625"
    for dynamic in ("Stream", "Channel"):
        browser.find_element("css selector", f'button[aria-label="Remove {dynamic}"]').click()
    save()
    assert not values(osds(token=identifier)[0], "Field")

    for kind in ("Date", "Time", "DateAndTime", "Image"):
        edit(identifier)
        choose("type", kind)
        if kind in ("Date", "DateAndTime"):
            choose("date-format", "dd/MM/yyyy")
        if kind in ("Time", "DateAndTime"):
            choose("time-format", "hh:mm:ss tt")
        if kind == "Image":
            assert field("image").get_property("value") == "emulator-mark"
        save()
        row, = osds(token=identifier)
        if kind in ("Date", "DateAndTime"):
            assert values(row, "DateFormat") == ["dd/MM/yyyy"]
        if kind in ("Time", "DateAndTime"):
            assert values(row, "TimeFormat") == ["hh:mm:ss tt"]

    edit(identifier)
    choose("position", "UpperRight")
    current = admin_source()
    admin_change(current, "update", token=identifier, overlay={"position": "LowerLeft", "image": "emulator-mark"})
    field("save").click()
    ready.until(lambda _: field("review").is_displayed())
    assert field("position").get_property("value") == "UpperRight" and not field("save").is_enabled()
    field("review").click()
    ready.until(lambda _: field("save").is_enabled())
    assert "LowerLeft" in field("saved-version").text
    assert field("position").get_property("value") == "UpperRight"
    save()
    browser.find_element("css selector", f'button[aria-label="Delete overlay {identifier}"]').click()
    confirm(True)
    ready.until(lambda _: field("status").text == "Overlay deleted.")
    navigate_sidebar(browser, "network")
    ready.until(lambda _: browser.current_url == ADMIN + "network")


def browser_contract(binary):
    options = webdriver.ChromeOptions()
    for flag in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--disable-background-networking",
                 "--force-prefers-reduced-motion",
                 "--window-size=1440,1000"):
        options.add_argument(flag)
    with tempfile.TemporaryDirectory(prefix="osrv-osd-browser-") as directory:
        config = configure(Path(directory))
        add_unused_source(config)
        with webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options) as browser:
            with running(binary, config):
                editor(browser)
            seed = config / "osd.config"
            seed.write_text(json.dumps({**json.loads(seed.read_text()), "assets": {}}))
            with running(binary, config):
                browser_login(browser, destination="channels")
                ready = WebDriverWait(browser, 20)
                ready.until(lambda driver: driver.find_element("id", "osd-add").is_enabled())
                browser.find_element("id", "osd-add").click()
                assert browser.find_element("id", "osd-images").is_displayed()
                types = Select(browser.find_element("id", "osd-type"))
                assert [item.get_property("value") for item in types.options] == ["Plain", "Date", "Time", "DateAndTime"]
    print("PASS Chromium OSD editing, scoped choices, pending topology, draft protection and no-image state")
