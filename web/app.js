"use strict";

(() => {
  const byId = (id) => document.getElementById(id);
  const restartButton = byId("restart");
  const refreshButton = byId("refresh");
  const dialog = byId("restart-dialog");
  const labels = {
    application: "Application", network: "Network", discovery: "Discovery", events: "Events",
    media: "Media", simulation: "Simulation", configuration_directory: "Configuration directory",
    logging_level: "Logging level", logging_output: "Logging output", onvif_authentication: "ONVIF authentication",
    web_authentication: "WebUI authentication", bind_ipv4: "Bind IPv4", http_port: "HTTP port",
    https_port: "HTTPS port", http_enabled: "HTTP enabled", https_enabled: "HTTPS enabled",
    https_endpoint: "HTTPS endpoint", service_endpoint: "Advertised web endpoint",
    advertised_web_scheme: "Advertised web protocol",
    rtsp_port: "RTSP port", advertised_ipv4: "Advertised IPv4", http_endpoint: "HTTP endpoint",
    rtsp_endpoint: "RTSP endpoint", rtp_port_min: "First RTP port", rtp_port_max: "Last RTCP port",
    http_port_forwarding: "HTTP forwarding simulation", rtsp_port_forwarding: "RTSP forwarding simulation",
    enabled: "Enabled", interface_ipv4: "Multicast interface", multicast_endpoint: "Multicast endpoint",
    pullpoint_endpoint: "PullPoint base URL", pullpoint_timeout_seconds: "Maximum PullPoint wait (seconds)",
    metadata_enabled: "Metadata transport", file_streaming_enabled: "File streaming",
    network_delay_ms: "Network delay (milliseconds)",
    Manufacturer: "Manufacturer", Model: "Model",
    FirmwareVersion: "Firmware version", SerialNumber: "Serial number", HardwareId: "Hardware ID"
  };
  let current = null;
  let busy = false;
  let refreshing = false;
  let configSignature = "";
  let statusError = false;

  function node(tag, text, className) {
    const element = document.createElement(tag);
    if (text !== undefined) element.textContent = String(text);
    if (className) element.className = className;
    return element;
  }

  function notify(text, type = "") {
    const notice = byId("notice");
    notice.textContent = text;
    notice.className = `notice ${type}`;
    notice.hidden = !text;
  }

  function connection(text, type) {
    byId("connection-label").textContent = text;
    byId("connection").className = `connection ${type}`;
  }

  function display(value) {
    if (value === "true" || value === true) return "Enabled";
    if (value === "false" || value === false) return "Disabled";
    return value === "" || value === null || value === undefined ? "—" : String(value);
  }

  function list(target, entries) {
    target.replaceChildren();
    for (const [key, value] of entries) {
      target.append(node("dt", labels[key] || key), node("dd", display(value), /endpoint/.test(key) ? "endpoint" : ""));
    }
  }

  function uptime(seconds) {
    const hours = Math.floor(seconds / 3600);
    const minutes = Math.floor((seconds % 3600) / 60);
    if (hours >= 24) return `${Math.floor(hours / 24)}d ${hours % 24}h`;
    if (hours) return `${hours}h ${minutes}m`;
    return `${minutes}m ${seconds % 60}s`;
  }

  function renderOverview(data) {
    const {settings, profiles} = data;
    byId("uptime").textContent = uptime(data.uptime_seconds);
    byId("process").textContent = `Process ${data.pid} · Current run`;
    const listeners = [];
    if (settings.network.http_enabled === "true") listeners.push(["HTTP", settings.network.http_port]);
    if (settings.network.https_enabled === "true") listeners.push(["HTTPS", settings.network.https_port]);
    byId("http-port").textContent = listeners.map(([, port]) => `:${port}`).join(" / ");
    byId("http-bind").textContent = `${settings.network.bind_ipv4} · ${listeners.map(([name]) => name).join(" + ")}`;
    byId("profile-count").textContent = profiles.length;
    byId("metadata-status").textContent = `Metadata transport ${settings.media.metadata_enabled === "true" ? "enabled" : "disabled"}`;
    list(byId("network-summary"), [
      ["service_endpoint", settings.network.service_endpoint], ["http_endpoint", settings.network.http_endpoint], ["https_endpoint", settings.network.https_endpoint],
      ["rtsp_endpoint", settings.network.rtsp_endpoint],
      ["pullpoint_endpoint", settings.events.pullpoint_endpoint],
      ["RTP / RTCP ports", `${settings.network.rtp_port_min}–${settings.network.rtp_port_max}`]
    ]);
    list(byId("device-summary"), Object.entries(settings.device));
  }

  function renderSettings(container, settings, keys) {
    const opened = new Set([...container.querySelectorAll("details[open]")].map((entry) => entry.dataset.section));
    const firstRender = !container.querySelector("details");
    container.replaceChildren();
    for (const key of keys) {
      const details = node("details");
      details.dataset.section = key;
      details.open = opened.has(key) || (firstRender && key === "application");
      const values = node("dl", undefined, "key-values");
      list(values, Object.entries(settings[key]).filter(([name]) => name !== "onvif_authentication"));
      details.append(node("summary", labels[key]), values);
      container.append(details);
    }
  }

  function renderConfiguration({profiles, settings}) {
    renderSettings(byId("settings"), settings, ["application", "media", "simulation"]);
    const profileBody = byId("profiles-body");
    profileBody.replaceChildren();
    const profileGroups = new Map();
    for (const profile of profiles) {
      const channel = profile.channel || "";
      if (!profileGroups.has(channel)) profileGroups.set(channel, []);
      profileGroups.get(channel).push(profile);
    }
    for (const [channel, group] of profileGroups) {
      if (channel || profileGroups.size > 1) {
        const row = node("tr", undefined, "profile-channel");
        const title = node("th", group[0].channel_name || channel || "Unassigned profiles");
        title.colSpan = 4; row.append(title); profileBody.append(row);
      }
      for (const profile of group) {
        const row = node("tr");
        const name = node("td", profile.Name || profile.token);
        name.append(node("span", profile.token, "subline mono"));
        row.append(name, node("td", profile.VideoEncoder || "—", "mono"), node("td", profile.AudioEncoder || "—", "mono"), node("td", profile.Metadata || "Not attached", profile.Metadata ? "mono" : "muted"));
        profileBody.append(row);
      }
    }
    if (!profiles.length) {
      const cell = node("td", "No media profiles configured.");
      cell.colSpan = 4;
      const row = node("tr");
      row.append(cell);
      profileBody.append(row);
    }
    const serviceBody = byId("services-body");
    serviceBody.replaceChildren();
    for (const service of Array.isArray(settings.services) ? settings.services : []) {
      const row = node("tr");
      const serviceName = service.endpoint.split("/").filter(Boolean).pop().replaceAll("_", " ");
      const name = node("td", serviceName.replace(/\b\w/g, (letter) => letter.toUpperCase()));
      const listing = node("td");
      listing.append(node("span", service.advertised === "true" ? "Listed" : "Not listed", service.advertised === "true" ? "badge" : "badge inactive"));
      row.append(name, node("td", service.endpoint, "endpoint"), listing);
      serviceBody.append(row);
    }
  }

  function render(data) {
    current = data;
    byId("last-update").textContent = `Updated ${new Date().toLocaleTimeString()}`;
    if (restartButton) {
      restartButton.disabled = busy || !data.reboot_available || data.reboot_pending;
      restartButton.title = data.reboot_available ? "" : "Restart is unavailable in this application";
    }
    connection(busy || data.reboot_pending ? "Restarting" : "Online", busy || data.reboot_pending ? "connecting" : "online");
    if (byId("overview")) renderOverview(data);
    const signature = JSON.stringify([data.settings, data.profiles]);
    if (signature === configSignature) return;
    configSignature = signature;
    if (byId("configuration")) renderConfiguration(data);
    if (byId("network")) renderSettings(byId("network-active-settings"), data.settings, ["network", "discovery", "events"]);
    if (byId("users")) byId("authentication-active").textContent = `Active scheme: ${data.settings.application.onvif_authentication}`;
  }

  async function getStatus() {
    const response = await window.adminFetch("/admin/api/status", {cache: "no-store", signal: AbortSignal.timeout(4000)});
    if (!response.ok) throw new Error(`Status request failed (HTTP ${response.status}).`);
    return response.json();
  }

  async function refresh(manual = false) {
    if (busy || refreshing) return;
    refreshing = true;
    if (refreshButton) refreshButton.disabled = true;
    try {
      render(await getStatus());
      if (manual || statusError) notify("");
      statusError = false;
    } catch (error) {
      statusError = true;
      connection("Offline", "offline");
      if (restartButton) restartButton.disabled = true;
      notify(`Application status is unavailable. ${error.message} Displayed settings may be out of date.`, "error");
    } finally {
      refreshing = false;
      if (refreshButton) refreshButton.disabled = busy;
    }
  }

  async function restart() {
    if (busy || !current?.reboot_available) return;
    busy = true;
    const previousInstance = current.instance_id;
    restartButton.disabled = true;
    restartButton.textContent = "Restarting…";
    connection("Restarting", "connecting");
    notify("Restarting the application. Waiting for it to reconnect…");
    try {
      try {
        const response = await window.adminFetch("/admin/api/reboot", {
          method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "reboot"},
          body: JSON.stringify({confirm: true}), signal: AbortSignal.timeout(5000)
        });
        if (response.status !== 202) {
          const result = await response.json();
          throw new Error(result.error || `Restart failed (HTTP ${response.status}).`);
        }
      } catch (error) {
        // Exec may close the connection before the browser finishes reading it.
        // A failed transport is ambiguous; only a new instance confirms success.
        if (!(error instanceof TypeError) && error.name !== "TimeoutError") throw error;
      }
      const deadline = Date.now() + 45000;
      while (Date.now() < deadline) {
        await new Promise((resolve) => setTimeout(resolve, 750));
        let data;
        try { data = await getStatus(); } catch { continue; }
        if (data.instance_id !== previousInstance) {
          busy = false;
          render(data);
          notify("Application restarted. The current configuration is now loaded.", "success");
          return;
        }
      }
      throw new Error("Restart could not be confirmed. If the HTTP address or port changed, open the new address. Otherwise, check the application logs.");
    } catch (error) {
      notify(error.message, "error");
    } finally {
      busy = false;
      restartButton.textContent = "Restart application";
      await refresh();
    }
  }

  refreshButton?.addEventListener("click", () => refresh(true));
  restartButton?.addEventListener("click", () => {
    dialog.returnValue = "cancel";
    dialog.showModal();
  });
  dialog?.addEventListener("close", () => { if (dialog.returnValue === "restart") restart(); });
  window.addEventListener("pageshow", (event) => { if (event.persisted) location.reload(); });
  refresh();
  setInterval(() => { if (!document.hidden) refresh(); }, 5000);
})();
