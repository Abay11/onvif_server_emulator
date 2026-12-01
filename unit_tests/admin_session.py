"""Authenticated test client for the WebUI; never used by production code."""
import http.cookiejar
import json
import os
import urllib.error
import urllib.request
from urllib.parse import urlsplit

_login = os.environ.get("OSRV_TEST_ADMIN_LOGIN", "a")
_password = os.environ.get("OSRV_TEST_ADMIN_PASSWORD", "a1")
_opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))


def set_credentials(login, password):
    global _login, _password, _opener
    _login, _password = login, password
    _opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))


def urlopen(request, timeout=15):
    url = request.full_url if isinstance(request, urllib.request.Request) else request
    parsed = urlsplit(url)
    try:
        response = _opener.open(request, timeout=timeout)
        if parsed.path not in ("/admin", "/admin/") or urlsplit(response.geturl()).path.rstrip("/") != "/admin/login":
            return response
        response.close()
    except urllib.error.HTTPError as error:
        if error.code != 401 or not parsed.path.startswith("/admin/") or parsed.path == "/admin/api/login":
            raise
        error.close()
    login = urllib.request.Request(f"{parsed.scheme}://{parsed.netloc}/admin/api/login",
                                   json.dumps({"login": _login, "password": _password}).encode(),
                                   {"Content-Type": "application/json", "X-ONVIF-Admin": "login"})
    with _opener.open(login, timeout=timeout) as response:
        assert response.status == 200
    if isinstance(request, urllib.request.Request):
        request.remove_header("Cookie")
    return _opener.open(request, timeout=timeout)


def browser_login(browser, login=None, password=None, destination=""):
    from selenium.webdriver.support.ui import WebDriverWait
    browser.get("http://127.0.0.1:8080/admin/login" + (f"?page={destination}" if destination else ""))
    browser.find_element("id", "login-username").send_keys(login or _login)
    browser.find_element("id", "login-password").send_keys(password or _password)
    browser.find_element("id", "login-submit").click()
    WebDriverWait(browser, 20).until(lambda driver: driver.current_url.endswith(f"/admin/{destination}"))


def sidebar_link(browser, section):
    return browser.find_element("css selector", f'.nav-link[href="/admin/{section}"]')


def navigate_sidebar(browser, section, accept=None):
    # ChromeDriver automatically accepts beforeunload during navigation. Observe
    # the native prompt through DevTools and respond before calling WebDriver again.
    from websocket import create_connection

    debugger = browser.capabilities["goog:chromeOptions"]["debuggerAddress"]
    with urllib.request.urlopen(f"http://{debugger}/json/list", timeout=5) as response:
        target = next(page for page in json.load(response) if page["id"] == browser.current_window_handle)
    connection = create_connection(target["webSocketDebuggerUrl"], timeout=10, suppress_origin=True)
    try:
        connection.send(json.dumps({"id": 1, "method": "Page.enable"}))
        while json.loads(connection.recv()).get("id") != 1:
            pass
        selector = json.dumps(f'.nav-link[href="/admin/{section}"]')
        connection.send(json.dumps({"id": 3, "method": "Runtime.evaluate",
                                    "params": {"expression": f"document.querySelector({selector}).click()"}}))
        while True:
            event = json.loads(connection.recv())
            if event.get("method") == "Page.javascriptDialogOpening":
                assert event["params"]["type"] == "beforeunload"
                assert accept is not None, "Navigation prompted after saving"
                connection.send(json.dumps({"id": 2, "method": "Page.handleJavaScriptDialog",
                                            "params": {"accept": accept}}))
                while (reply := json.loads(connection.recv())).get("id") != 2:
                    pass
                assert "error" not in reply, reply
                return
            if event.get("method") == "Page.frameNavigated" and "parentId" not in event["params"]["frame"]:
                assert accept is None, "Navigation discarded the draft without prompting"
                return
    finally:
        connection.close()
