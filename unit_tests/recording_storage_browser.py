#!/usr/bin/env python3
"""Exercise the Recordings page in Chromium against a disposable three-channel server."""

import argparse
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import subprocess
import tempfile

from selenium import webdriver
from selenium.common.exceptions import StaleElementReferenceException
from selenium.webdriver.common.keys import Keys
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.support.ui import Select, WebDriverWait

from config_validation_smoke import wait
from rtsp_forward_audio_smoke import configure


def open_snapshot(browser, snapshot):
    script = browser.execute_cdp_cmd("Page.addScriptToEvaluateOnNewDocument", {"source": """
        const recordingsFetch = window.fetch;
        const recordingsSnapshot = %s;
        window.fetch = (url, options) => url === "/admin/api/recordings" && options?.method !== "POST"
            ? Promise.resolve(recordingsSnapshot === null ? new Response("", {status: 503})
                : Response.json(recordingsSnapshot))
            : recordingsFetch(url, options);
    """ % json.dumps(snapshot)})
    try:
        browser.refresh()
    finally:
        browser.execute_cdp_cmd("Page.removeScriptToEvaluateOnNewDocument", script)


def plot_pixels(browser, field, *positions):
    return browser.execute_script("""
        const [canvas, ...positions] = arguments;
        const context = canvas.getContext("2d");
        return positions.map(position => context.getImageData(
            Math.floor(canvas.width * position), Math.floor(canvas.height / 2), 1, 1
        ).data[3] > 127);
    """, field("archive-plot"), *positions)


def check_archive_zoom(browser, ready, field):
    plot = field("archive-plot")
    x, y = browser.execute_script("""
        arguments[0].scrollIntoView({block: "center", behavior: "instant"});
        const {left, top, width, height} = arguments[0].getBoundingClientRect();
        return [Math.round(left + width * .12), Math.round(top + height / 2)];
    """, plot)

    def wheel(delta):
        browser.execute_cdp_cmd("Input.dispatchMouseEvent", {
            "type": "mouseWheel", "x": x, "y": y, "deltaX": 0, "deltaY": delta,
        })

    full_hour = field("archive-window-status").text
    ready.until(lambda _: len(field("archive-axis").find_elements("css selector", ".archive-tick-major")) >= 3)
    wheel(-120)
    ready.until(lambda _: "elapsed minutes" in field("archive-window-status").text)
    assert Select(field("archive-window")).first_selected_option.text == "Custom range"
    assert plot_pixels(browser, field, .12) == [True]
    for _ in range(10):
        wheel(-150)
    ready.until(lambda _: "5 elapsed seconds" in field("archive-window-status").text)
    assert field("archive-zoom-in").get_property("disabled")
    assert any("00:07:" in tick.text for tick in field("archive-axis").find_elements("css selector", ".archive-tick-major"))
    assert "00:10:00.123456" in field("archive-pointer").text
    assert plot_pixels(browser, field, .12) == [True]
    wheel(120)
    ready.until(lambda _: not field("archive-zoom-in").get_property("disabled"))
    field("archive-later").send_keys(Keys.ENTER)
    assert plot_pixels(browser, field, .12) == [True]
    Select(field("archive-window")).select_by_index(1)
    assert field("archive-window-status").text == full_hour


def check_archive_channels(browser, ready, field, row):
    coverage = [{"start": "2020-01-30T23:59:59.999999Z", "end": "2020-02-01T05:00:00.000000Z"}]
    open_snapshot(browser, {
        "channels": [{"token": "Channel0", "name": "Channel 1",
                      "profiles": [{"token": "profile0", "name": "Main"}]}],
        "jobs": [{"channel": "Channel9", "name": "Retired channel", "profile": "retired",
                  "mode": "Idle", "coverage": coverage}],
    })
    ready.until(lambda _: row(9))
    archive = Select(field("archive-channel"))
    assert archive.first_selected_option.text == "Retired channel"
    day = lambda date: field("archive-days").find_element("css selector", f'button[data-date="{date}"]')
    assert day("2020-01-31").get_attribute("aria-pressed") == "true"
    assert day("2020-01-30").get_attribute("data-covered") == "true"
    assert day("2020-01-31").get_attribute("data-covered") == "true"
    assert "1 recorded interval" in row(9).text
    assert not row(9).find_elements("tag name", "details")
    check = row(0).find_element("css selector", 'input[type="checkbox"]')
    check.click()
    archive.select_by_value("Channel0")
    assert "No footage" in field("archive-status").text
    assert day("2020-01-31").get_attribute("aria-pressed") == "true"
    assert day("2020-01-31").get_attribute("data-covered") == "false"
    archive.select_by_value("Channel9")
    assert check.is_selected()
    field("archive-next-month").click()
    assert day("2020-02-01").get_attribute("data-covered") == "false"
    day("2020-02-01").click()
    assert day("2020-02-01").get_attribute("aria-pressed") == "true"
    field("archive-latest").click()
    assert day("2020-01-31").get_attribute("aria-pressed") == "true"
    open_snapshot(browser, {"channels": [], "jobs": []})
    ready.until(lambda _: "No channels are available" in field("archive-status").text)
    open_snapshot(browser, None)
    ready.until(lambda _: "could not be loaded" in field("archive-load-status").text)
    assert not field("archive-status").is_displayed()
    browser.refresh()
    ready.until(lambda _: row(2))
    assert Select(field("archive-channel")).first_selected_option.get_attribute("value") == "Channel0"
    today = browser.execute_script("return new Intl.DateTimeFormat('sv-SE').format(new Date())")
    assert day(today).get_attribute("aria-pressed") == "true"
    assert field("archive-latest").get_property("disabled")


def check_archive_timeline(browser, ready, field):
    def span(start, end):
        return {"start": start, "end": end}

    dense_start = datetime(2020, 11, 1, 7, tzinfo=timezone.utc)
    dense = [span((dense_start + timedelta(seconds=i * 2)).isoformat().replace("+00:00", "Z"),
                  (dense_start + timedelta(seconds=i * 2 + 1)).isoformat().replace("+00:00", "Z"))
             for i in range(1500)]
    open_snapshot(browser, {
        "channels": [],
        "jobs": [
            {"channel": "spring", "name": "Spring", "profile": "spring", "mode": "Active",
             "coverage": [
                 span("2020-03-08T04:50:00.123456Z", "2020-03-08T05:10:00.123456Z"),
                 span("2020-03-08T05:30:00.000001Z", "2020-03-08T05:40:00.999999Z"),
                 span("2020-03-08T05:59:59.999999Z", "2020-03-08T06:00:00.000001Z"),
                 span("2020-03-08T17:00:00Z", "2020-03-08T18:00:00Z"),
             ]},
            {"channel": "fall", "name": "Fall", "profile": "fall", "mode": "Idle",
             "coverage": [span("2020-11-01T05:10:00Z", "2020-11-01T05:50:00Z"),
                          span("2020-11-01T06:10:00Z", "2020-11-01T06:50:00Z"), *dense]},
        ],
    })
    status = lambda: field("archive-window-status").text
    ready.until(lambda _: "23 elapsed hours" in status())
    assert plot_pixels(browser, field, 11.5 / 23, 12.5 / 23, 13.5 / 23) == [False, True, False]
    assert len([option for option in Select(field("archive-window")).options if not option.get_property("hidden")]) == 24
    assert all("02:00" not in option.text for option in Select(field("archive-window")).options)
    field("archive-window").send_keys(Keys.ARROW_DOWN, Keys.ENTER)
    ready.until(lambda _: "3 recorded intervals · 1 elapsed hour" in status())
    assert plot_pixels(browser, field, .08, .33, .57, .81) == [True, False, True, False]
    details = field("archive-details")
    details.find_element("tag name", "summary").send_keys(Keys.SPACE)
    assert details.get_property("open")
    intervals = field("archive-intervals").text
    assert "00:00:00.000000 GMT-5" in intervals and "00:10:00.123456 GMT-5" in intervals
    assert "00:30:00.000001 GMT-5" in intervals and "01:00:00.000000 GMT-5" in intervals
    check_archive_zoom(browser, ready, field)

    Select(field("archive-channel")).select_by_value("fall")
    field("archive-latest").send_keys(Keys.ENTER)
    ready.until(lambda _: "25 elapsed hours" in status())
    assert plot_pixels(browser, field, 1.5 / 25, 2 / 25, 2.5 / 25) == [True, False, True]
    hours = Select(field("archive-window"))
    assert len([option for option in hours.options if not option.get_property("hidden")]) == 26
    assert "01:00 GMT-4 – 01:00 GMT-5" in hours.options[2].text
    assert "01:00 GMT-5" in hours.options[3].text
    assert "01:10:00.000000 GMT-4" in field("archive-intervals").text
    assert "01:10:00.000000 GMT-5" in field("archive-intervals").text
    assert len(field("archive-intervals").find_elements("tag name", "li")) == 20
    field("archive-next-page").send_keys(Keys.ENTER)
    assert "21–40 of 1502 intervals" == field("archive-page").text
    assert field("archive-intervals").get_property("start") == 21
    assert len(field("archive-intervals").find_elements("tag name", "li")) == 20

    def layout():
        return browser.execute_script("""
            const [calendar, plot, panel, left, right] = Array.from(arguments, element => element.getBoundingClientRect());
            return {calendarTop: calendar.top, plotBottom: plot.bottom, plotWidth: plot.width,
                    panelWidth: panel.width, panelRight: panel.right, plotRight: plot.right,
                    leftLabelRight: left.right, rightLabelLeft: right.left, rightLabelRight: right.right};
        """, field("archive-days"), field("archive-plot"), field("archive"),
            field("archive-axis").find_element("css selector", ".archive-tick-start"),
            field("archive-axis").find_element("css selector", ".archive-tick-end"))

    wide = layout()
    assert wide["plotBottom"] < wide["calendarTop"] and wide["plotWidth"] > wide["panelWidth"] * .9
    browser.set_window_size(360, 920)
    assert browser.execute_script("return innerWidth") == 360
    narrow = layout()
    assert narrow["plotBottom"] < narrow["calendarTop"]
    assert 180 < narrow["plotWidth"] < wide["plotWidth"] and narrow["plotRight"] < narrow["panelRight"]
    assert narrow["leftLabelRight"] < narrow["rightLabelLeft"] < narrow["rightLabelRight"] < narrow["panelRight"]
    ready.until(lambda _: browser.execute_script(
        "return Math.abs(arguments[0].width / devicePixelRatio - arguments[0].getBoundingClientRect().width) <= 1",
        field("archive-plot")))
    assert plot_pixels(browser, field, 1.5 / 25, 2 / 25, 2.5 / 25) == [True, False, True]
    for _ in range(11):
        field("archive-zoom-in").send_keys(Keys.ENTER)
    ready.until(lambda _: "elapsed seconds" in status())
    zoomed = layout()
    assert zoomed["leftLabelRight"] < zoomed["rightLabelLeft"] < zoomed["rightLabelRight"] < zoomed["panelRight"]
    browser.set_window_size(1440, 1000)
    browser.refresh()
    ready.until(lambda _: "No footage on this date" in status())


def check(browser):
    ready = WebDriverWait(browser, 10, ignored_exceptions=(StaleElementReferenceException,))
    field = lambda name: browser.find_element("id", name)
    browser.get("http://127.0.0.1:8080/admin/recordings")
    field("login-username").send_keys("a")
    field("login-password").send_keys("a1")
    field("login-submit").click()
    row = lambda channel: browser.find_element("css selector", f'tr[data-channel="Channel{channel}"]')
    ready.until(lambda _: row(2))
    check_archive_channels(browser, ready, field, row)
    check_archive_timeline(browser, ready, field)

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
    for name, value in (("recording-min", 10), ("recording-max", 10), ("gap-min", 5), ("gap-max", 5)):
        browser.execute_script("arguments[0].value = arguments[1]", field(name), value)
    choose(0)
    field("archive-previous-month").send_keys(Keys.ENTER)
    first_date = field("archive-days").find_element("tag name", "button")
    assert "no footage" in first_date.get_attribute("aria-label")
    first_date.send_keys(Keys.ENTER)
    assert browser.switch_to.active_element.get_attribute("aria-pressed") == "true"
    field("archive-next-month").click()
    viewed_date = field("archive-date").text
    displayed_month = field("archive-month").text
    archive_channel = lambda: Select(field("archive-channel"))
    archive_channel().select_by_value("Channel1")
    assert field("archive-date").text == viewed_date
    archive_channel().select_by_value("Channel0")
    assert row(0).find_element("css selector", 'input[type="checkbox"]').is_selected()
    assert not row(1).find_element("css selector", 'input[type="checkbox"]').is_selected()
    assert field("recordings-start").get_property("value") == "2020-01-01T00:00"
    assert field("recordings-end").get_property("value") == "2020-01-01T00:00:42"
    assert Select(field("recordings-template")).first_selected_option.get_attribute("value") == "randomized"
    browser.execute_script("arguments[0].value = '1'", field("recording-max"))
    field("recordings-apply").click()
    message("positive and ordered")
    browser.execute_script("arguments[0].value = '10'", field("recording-max"))
    field("recordings-apply").click()
    message("Historical footage saved")
    assert "3 recorded intervals" in row(0).text and "No footage" in row(1).text
    assert field("archive-date").text == viewed_date and field("archive-month").text == displayed_month
    field("archive-latest").click()
    viewed_date = field("archive-date").text
    assert "3 recorded intervals" in field("archive-window-status").text

    Select(field("recordings-template")).select_by_value("continuous")
    archive_channel().select_by_value("Channel1")
    assert "No footage on this date" in field("archive-window-status").text
    choose(0)
    choose(1)
    field("recordings-apply").click()
    ready.until(lambda _: "1 recorded interval" in row(1).text)
    assert archive_channel().first_selected_option.get_attribute("value") == "Channel1"
    assert field("archive-date").text == viewed_date
    assert "1 recorded interval" in field("archive-window-status").text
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
    assert "1 recorded interval" in field("archive-window-status").text
    action(0, "Clear footage")
    browser.switch_to.alert.accept()
    ready.until(lambda _: "No footage" in row(0).text)
    assert field("archive-date").text == viewed_date
    assert "No footage on this date" in field("archive-window-status").text
    assert field("archive-days").find_element("css selector", '[aria-pressed="true"]').get_attribute(
        "data-covered") == "false"
    archive_channel().select_by_value("Channel1")

    def wait_for_live_coverage(summary):
        def published(_):
            text = row(1).text
            if "Active" in text and summary in text:
                return True
            field("recordings-refresh").click()
            return False

        ready.until(published)

    action(1, "Start")
    message("Recording started")
    wait_for_live_coverage("2 recorded intervals")
    action(1, "Clear footage")
    browser.switch_to.alert.accept()
    message("Cleared footage")
    wait_for_live_coverage("1 recorded interval")
    assert "1 recorded interval" in row(2).text
    check_archive_refresh(browser, ready, field, row, action, message)

    Select(field("recordings-template")).select_by_value("randomized")
    for name, value in (("recording-min", 600), ("recording-max", 3600), ("gap-min", 3600), ("gap-max", 7200)):
        assert field(name).get_property("valueAsNumber") == value
    for name, value in (("start", "2020-01-01T00:00"), ("end", "2020-01-01T00:20")):
        browser.execute_script("arguments[0].value = arguments[1]", field(f"recordings-{name}"), value)
    choose(0)
    field("recordings-apply").click()
    message("Historical footage saved")
    assert "600–3600s recording, 3600–7200s gap" in row(0).text
    print("PASS Chromium recording storage: zoom, layout, refresh, fill defaults, reload, and clear")


def check_archive_refresh(browser, ready, field, row, action, message):
    browser.execute_script("""
        const original = window.adminFetch;
        window.archiveGetMode = "fail";
        window.adminFetch = (url, options) => {
            if (url !== "/admin/api/recordings" || options.method === "POST") return original(url, options);
            if (window.archiveGetMode === "fail") return Promise.resolve(new Response("", {status: 503}));
            if (window.archiveGetMode === "delay") {
                return new Promise(resolve => {
                    window.releaseArchiveGet = () => resolve(Response.json({channels: [], jobs: []}));
                });
            }
            return original(url, options);
        };
    """)
    viewed_date = field("archive-date").text
    field("recordings-refresh").click()
    ready.until(lambda _: "stale" in field("archive-load-status").text)
    assert field("archive-date").text == viewed_date and "Active" in row(1).text
    action(1, "Stop")
    message("Recording stopped")
    assert "stale" in field("archive-load-status").text and "Active" in row(1).text

    browser.execute_script('window.archiveGetMode = "delay"')
    field("recordings-refresh").click()
    ready.until(lambda _: browser.execute_script("return typeof window.releaseArchiveGet === 'function'"))
    browser.execute_script('window.archiveGetMode = "normal"')
    field("recordings-refresh").click()
    ready.until(lambda _: not field("archive-load-status").is_displayed())
    assert "Idle" in row(1).text
    browser.execute_async_script("""
        const done = arguments[0];
        window.releaseArchiveGet();
        requestAnimationFrame(() => requestAnimationFrame(done));
    """)
    assert "Idle" in row(1).text
    assert Select(field("archive-channel")).first_selected_option.get_attribute("value") == "Channel1"
    assert field("archive-date").text == viewed_date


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
                for argument in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--window-size=1440,1000",
                                 "--lang=en-US"):
                    options.add_argument(argument)
                with webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options) as browser:
                    browser.execute_cdp_cmd("Emulation.setTimezoneOverride", {"timezoneId": "America/New_York"})
                    browser.execute_cdp_cmd("Page.addScriptToEvaluateOnNewDocument", {"source": """
                        document.addEventListener("DOMContentLoaded", () => {
                            document.documentElement.style.scrollBehavior = "auto";
                        });
                    """})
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
