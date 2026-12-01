#!/usr/bin/env python3
"""Optional Chromium/Selenium check for save validation modals and retained drafts."""
from admin_session import browser_login, navigate_sidebar
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from selenium import webdriver
from selenium.webdriver.chrome.service import Service
from selenium.webdriver.common.by import By
from selenium.webdriver.support.ui import WebDriverWait

from config_validation_smoke import wait


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path("build/main"))
    parser.add_argument("--screenshot", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="config-modal-") as directory:
        configs = Path(directory) / "configs"
        shutil.copytree(root / "server_configs", configs)
        target = configs / "channels.config"
        original = target.read_bytes()
        config = json.loads(original)
        config["TypoSetting"] = "never-echo-this-secret"
        invalid = json.dumps(config).encode()
        env = dict(os.environ, ONVIF_ADVERTISED_IPV4="127.0.0.1", ONVIF_DISCOVERY_INTERFACE_IPV4="127.0.0.1")
        with (Path(directory) / "server.log").open("w+") as log:
            process = subprocess.Popen([str(args.binary.resolve()), str(configs)], env=env,
                                       stdout=log, stderr=subprocess.STDOUT)
            browser = None
            try:
                wait(process)
                # Startup validates the topology. Introduce the invalid disk setting
                # afterward so a detector rule save exercises the write gate.
                target.write_bytes(invalid)
                options = webdriver.ChromeOptions()
                for option in ("--headless", "--no-sandbox", "--disable-dev-shm-usage", "--disable-background-networking", "--window-size=1440,1000"):
                    options.add_argument(option)
                browser = webdriver.Chrome(service=Service("/usr/bin/chromedriver"), options=options)
                ready = WebDriverWait(browser, 20)
                browser.execute_cdp_cmd("Emulation.setEmulatedMedia", {"features": [{"name": "prefers-reduced-motion", "value": "reduce"}]})
                browser_login(browser)
                browser.get("http://127.0.0.1:8080/admin/detectors")
                ready.until(lambda driver: len(driver.find_elements(By.CSS_SELECTOR, "#detector-catalog details")) == 6)
                family = browser.find_elements(By.CSS_SELECTOR, "#detector-catalog details")[0]
                family.find_element(By.TAG_NAME, "summary").click()
                next(button for button in family.find_elements(By.TAG_NAME, "button") if button.text == "Create rule").click()
                name = ready.until(lambda driver: driver.find_element(By.CSS_SELECTOR, "#detector-settings input[data-validation-path='Name']"))
                name.clear()
                name.send_keys("Popup browser test")
                browser.find_element(By.CSS_SELECTOR, "#detector-settings button[type='submit']").click()
                ready.until(lambda driver: driver.find_element(By.ID, "config-error-dialog").get_property("open"))
                popup = browser.find_element(By.ID, "config-error-dialog")
                assert "channels.config" in popup.text and "TypoSetting" in popup.text
                assert "never-echo-this-secret" not in popup.text
                assert target.read_bytes() == invalid
                if args.screenshot:
                    browser.save_screenshot(str(args.screenshot))
                popup.find_element(By.TAG_NAME, "button").click()
                ready.until(lambda driver: not driver.find_element(By.ID, "config-error-dialog").get_property("open"))
                assert name.get_property("value") == "Popup browser test"
                name.clear()
                browser.find_element(By.CSS_SELECTOR, "#detector-settings button[type='submit']").click()
                ready.until(lambda driver: driver.find_element(By.ID, "config-error-dialog").get_property("open"))
                assert "/rule/Name" in browser.find_element(By.ID, "config-error-dialog").text
                browser.switch_to.active_element.send_keys("\ue00c")  # Escape dismisses the native dialog.
                ready.until(lambda driver: not driver.find_element(By.ID, "config-error-dialog").get_property("open"))
                name.send_keys("Popup browser test")
                target.write_bytes(original)
                browser.find_element(By.CSS_SELECTOR, "#detector-settings button[type='submit']").click()
                ready.until(lambda driver: "Detector settings updated." in driver.find_element(By.ID, "detector-message").text)
                analytics = json.loads(target.read_bytes())["channels"][0]["media"]["Analytics"]
                assert any(rule["Name"] == "Popup browser test" for rule in analytics[0]["rules"])
                assert not browser.find_element(By.ID, "config-error-dialog").get_property("open")
                saved = target.read_bytes()
                coordinate = "#detector-settings .detector-point input"
                point = browser.find_element(By.CSS_SELECTOR, coordinate)
                saved_value = point.get_property("value")
                point.clear()
                point.send_keys("17")
                assert "Unsaved changes" in browser.find_element(By.ID, "detector-message").text
                navigate_sidebar(browser, "journal", accept=True)
                ready.until(lambda driver: driver.current_url.endswith("/admin/journal"))
                assert target.read_bytes() == saved
                browser.back()
                rule = '//*[@id="detector-catalog"]//button[normalize-space()="Popup browser test"]'
                ready.until(lambda driver: driver.find_element(By.XPATH, rule)).click()
                assert browser.find_element(By.CSS_SELECTOR, coordinate).get_property("value") == saved_value
                print("PASS Chromium: save opens schema error modal, no value leakage, draft retained, local validation modal, "
                      "Escape/close, corrected save and confirmed draft discard on navigation")
            except BaseException:
                if browser and args.screenshot:
                    browser.save_screenshot(str(args.screenshot))
                log.flush()
                log.seek(0)
                print(log.read())
                raise
            finally:
                if browser:
                    browser.quit()
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    main()
