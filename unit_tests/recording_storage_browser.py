#!/usr/bin/env python3
"""Exercise the Recordings page in Chromium against a disposable three-channel server."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from selenium import webdriver
from selenium.common.exceptions import StaleElementReferenceException
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.support.ui import Select, WebDriverWait

from config_validation_smoke import wait
from rtsp_forward_audio_smoke import configure


def check(browser):
    ready = WebDriverWait(browser, 10, ignored_exceptions=(StaleElementReferenceException,))
    field = lambda name: browser.find_element("id", name)
    browser.get("http://127.0.0.1:8080/admin/recordings")
    field("login-username").send_keys("a")
    field("login-password").send_keys("a1")
    field("login-submit").click()
    row = lambda channel: browser.find_element("css selector", f'tr[data-channel="Channel{channel}"]')
    ready.until(lambda _: row(2))

    def set_period():
        for name, value in (("start", "2020-01-01T00:00:00"), ("end", "2020-01-01T00:00:42")):
            browser.execute_script("arguments[0].value = arguments[1]", field(f"recordings-{name}"), value)

    def choose(channel):
        row(channel).find_element("css selector", 'input[type="checkbox"]').click()

    def message(text):
        ready.until(lambda _: text in field("recordings-message").text)

    def action(channel, label):
        next(button for button in row(channel).find_elements("tag name", "button") if button.text == label).click()

    set_period()
    field("recordings-apply").click()
    message("Select at least one channel")
    Select(field("recordings-template")).select_by_value("randomized")
    choose(0)
    browser.execute_script("arguments[0].value = '1'", field("recording-max"))
    field("recordings-apply").click()
    message("positive and ordered")
    browser.execute_script("arguments[0].value = '10'", field("recording-max"))
    field("recordings-apply").click()
    message("Historical footage saved")
    assert "3 recorded intervals" in row(0).text and "No footage" in row(1).text

    Select(field("recordings-template")).select_by_value("continuous")
    choose(0)
    choose(1)
    field("recordings-apply").click()
    ready.until(lambda _: "1 recorded interval" in row(1).text)
    assert "No footage" in row(2).text
    field("recordings-select-all").click()
    field("recordings-apply").click()
    ready.until(lambda _: "1 recorded interval" in row(2).text)
    browser.refresh()
    ready.until(lambda _: "1 recorded interval" in row(2).text)
    assert all("1 recorded interval" in row(channel).text for channel in range(3))

    action(0, "Clear footage")
    alert = browser.switch_to.alert
    assert "Channel 1" in alert.text
    alert.dismiss()
    assert "1 recorded interval" in row(0).text
    action(0, "Clear footage")
    browser.switch_to.alert.accept()
    ready.until(lambda _: "No footage" in row(0).text)
    action(1, "Start")
    ready.until(lambda _: "Active" in row(1).text and "2 recorded intervals" in row(1).text)
    action(1, "Clear footage")
    browser.switch_to.alert.accept()
    ready.until(lambda _: "Active" in row(1).text and "1 recorded interval" in row(1).text)
    assert "1 recorded interval" in row(2).text
    print("PASS Chromium recording storage: subset and all-channel fill, reload, validation, Active and Idle clear")


def main(binary):
    with tempfile.TemporaryDirectory(prefix="onvif-recording-browser-") as temporary:
        directory = Path(temporary)
        config = directory / "configs"
        configure(config, False)
        (config / "recording_archive.json").unlink(missing_ok=True)
        common = config / "common.config"
        settings = json.loads(common.read_text())
        settings["recording"]["initialize_archive"] = False
        common.write_text(json.dumps(settings))
        discovery = config / "discovery.config"
        discovery.write_text(json.dumps({"enabled": False}))
        with (directory / "server.log").open("w+") as log:
            process = subprocess.Popen([str(binary.resolve()), str(config)], stdout=log, stderr=subprocess.STDOUT)
            try:
                wait(process)
                options = webdriver.ChromeOptions()
                for argument in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--window-size=1440,1000"):
                    options.add_argument(argument)
                with webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options) as browser:
                    check(browser)
            except BaseException:
                log.seek(0)
                print(log.read())
                raise
            finally:
                process.terminate()
                process.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    main(parser.parse_args().binary)
