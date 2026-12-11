"use strict";

(() => {
  const page = document.getElementById("io");
  if (!page) return;

  const get = id => document.getElementById(`io-${id}`);
  const endpoint = "/admin/api/io";
  const form = get("settings"), fields = form.elements;
  const inputRows = new Map(), relayRows = new Map();
  let config, timer, polling, dirty = false, saving = false, visible = true;

  function element(tag, value = "", className) {
    const node = document.createElement(tag);
    node.textContent = value;
    if (className) node.className = className;
    return node;
  }

  function report(message = "", error = false) {
    const notice = get("message");
    notice.hidden = !message;
    notice.textContent = message;
    notice.classList.toggle("error", error);
  }

  async function request(path, values, signal = AbortSignal.timeout(5000)) {
    const options = {signal};
    if (values) Object.assign(options, {
      method: "POST",
      headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "io"},
      body: JSON.stringify(values)
    });
    const response = await window.adminFetch(endpoint + path, options);
    const data = await response.json();
    if (!response.ok) throw new Error(data.error || `Device I/O request failed (${response.status})`);
    return data;
  }

  function button(label, action) {
    const control = element("button", label, "button secondary");
    control.type = "button";
    control.addEventListener("click", action);
    return control;
  }

  function relaySettings(token, settings) {
    const group = element("fieldset", "", "io-relay-settings");
    group.append(element("legend", `Settings for ${token}`));
    const field = (label, control) => {
      const wrapper = element("label", label);
      wrapper.append(control);
      group.append(wrapper);
      return wrapper;
    };
    const mode = element("select");
    mode.name = "relayMode";
    mode.add(new Option("Bistable", "Bistable"));
    mode.add(new Option("Monostable", "Monostable"));
    mode.value = settings.mode;
    field("Mode", mode);
    const idle = element("select");
    idle.name = "relayIdleState";
    idle.add(new Option("Normally open", "open"));
    idle.add(new Option("Normally closed", "closed"));
    idle.value = settings.idleState;
    field("Idle state", idle);
    const delay = element("input");
    Object.assign(delay, {type: "number", name: "relayDelay", min: 1, max: 120000, step: 1, required: true,
      value: Number(settings.delayMilliseconds) || 1000});
    const delayField = field("Delay (ms)", delay);
    const showDelay = () => {
      delayField.hidden = mode.value !== "Monostable";
      delay.disabled = delayField.hidden;
    };
    mode.addEventListener("change", showDelay);
    showDelay();
    return {group, mode, idle, delay, savedBistableDelay: settings.mode === "Bistable" ? Number(settings.delayMilliseconds) : 0};
  }

  function relayCommands(token) {
    const actions = element("div", "", "io-relay-actions");
    const controls = [];
    for (const [label, state] of [["Activate", "active"], ["Deactivate", "inactive"]]) {
      const control = button(label, async () => {
        controls.forEach(item => { item.disabled = true; });
        try {
          display(await request("", {action: "set-relay-state", token, state}));
          report();
          poll();
        } catch (error) {
          report(error.message, true);
        } finally {
          controls.forEach(item => { item.disabled = false; });
        }
      });
      control.setAttribute("aria-label", `${label} ${token}`);
      controls.push(control);
      actions.append(control);
    }
    return actions;
  }

  function updateDraftState() {
    get("save").disabled = saving || !dirty;
    get("restart").hidden = !config || (fields.pendingInputs.valueAsNumber === config.inputs.length &&
      fields.pendingRelays.valueAsNumber === config.relays.length);
  }

  function render(next) {
    config = next;
    dirty = false;
    for (const [field, count] of [["pendingInputs", next.pendingInputs], ["pendingRelays", next.pendingRelays]]) {
      fields[field].max = next.maxPorts;
      fields[field].value = count;
    }
    get("input-count").textContent = `${next.inputs.length} running · ${next.pendingInputs} saved`;
    get("relay-count").textContent = `${next.relays.length} running · ${next.pendingRelays} saved`;
    fields.enabled.checked = next.simulation.enabled === "true";
    fields.automatic.checked = next.simulation.automatic === "true";
    fields.interval.value = next.simulation.interval;

    inputRows.clear();
    relayRows.clear();
    const inputs = get("inputs"), relays = get("relays");
    inputs.replaceChildren();
    relays.replaceChildren();
    if (!next.inputs.length) inputs.append(element("p", "No Digital Inputs are running."));
    if (!next.relays.length) relays.append(element("p", "No Relay Outputs are running."));

    for (const {token} of next.inputs) {
      const row = element("div", "", "io-port");
      const state = element("span", "Reading state…", "io-state");
      const lamp = element("span", "", "io-led");
      lamp.setAttribute("aria-hidden", "true");
      const run = button("Run once", async () => {
        run.disabled = true;
        try {
          display(await request("", {action: "run-once", token}));
          report();
        } catch (error) {
          report(error.message, true);
        }
      });
      run.disabled = true;
      run.setAttribute("aria-label", `Run once for ${token}`);
      row.append(element("strong", token), lamp, state, run);
      inputs.append(row);
      inputRows.set(token, {state, lamp, run});
    }

    for (const {token, inputs: linked, settings} of next.relays) {
      const row = element("div", "", "io-port io-relay");
      const state = element("span", "Reading state…", "io-state");
      const graphic = element("span", "", "io-contact");
      graphic.setAttribute("aria-hidden", "true");
      graphic.append(element("span"));
      const wiring = element("fieldset", "", "io-links");
      wiring.append(element("legend", `Inputs linked to ${token}`));
      const checks = new Map();
      for (const port of next.inputs) {
        const label = element("label");
        const check = document.createElement("input");
        check.type = "checkbox";
        check.checked = linked.includes(port.token);
        label.append(check, document.createTextNode(port.token));
        wiring.append(label);
        checks.set(port.token, check);
      }
      if (!checks.size) wiring.append(element("p", "No Digital Inputs are available to link."));
      const editor = relaySettings(token, settings);
      row.append(element("strong", token), graphic, state, relayCommands(token), editor.group, wiring);
      relays.append(row);
      relayRows.set(token, {state, graphic, checks, ...editor});
    }
    form.hidden = false;
    updateDraftState();
  }

  function display(status) {
    for (const {token, active} of status.inputs) {
      const row = inputRows.get(token);
      if (!row) continue;
      const isActive = active === "true";
      row.lamp.classList.toggle("lit", isActive);
      row.state.textContent = isActive ? "Active" : "Inactive";
      row.run.disabled = isActive;
      row.run.title = isActive ? "This Digital Input is already active" : "";
    }
    for (const {token, active, closed} of status.relays) {
      const row = relayRows.get(token);
      if (!row) continue;
      row.graphic.classList.toggle("closed", closed === "true");
      row.state.textContent = `${closed === "true" ? "Closed" : "Open"} · ${active === "true" ? "Active" : "Inactive"}`;
    }
  }

  async function poll() {
    clearTimeout(timer);
    polling?.abort();
    const current = new AbortController();
    polling = current;
    const signal = AbortSignal.any([current.signal, AbortSignal.timeout(4000)]);
    try {
      const status = await request("/status", null, signal);
      if (!signal.aborted) {
        display(status);
        page.classList.remove("io-unavailable");
      }
    } catch (error) {
      if (!current.signal.aborted) {
        page.classList.add("io-unavailable");
        for (const row of inputRows.values()) row.run.disabled = true;
      }
    } finally {
      if (visible && !current.signal.aborted) timer = setTimeout(poll, 400);
    }
  }

  async function reload() {
    if (dirty && !window.confirm("Discard your unsaved Input / Output edits?")) return;
    try {
      render(await request(""));
      report();
      poll();
    } catch (error) {
      report(error.message, true);
    }
  }

  function markDirty() {
    dirty = true;
    updateDraftState();
  }
  form.addEventListener("input", markDirty);
  form.addEventListener("change", markDirty);
  form.addEventListener("submit", async event => {
    event.preventDefault();
    if (saving || !dirty) return;
    const draft = {
      action: "save", revision: config.revision,
      pendingInputs: fields.pendingInputs.valueAsNumber, pendingRelays: fields.pendingRelays.valueAsNumber,
      simulation: {enabled: fields.enabled.checked, automatic: fields.automatic.checked, interval: fields.interval.valueAsNumber},
      relays: [...relayRows].map(([token, row]) => ({
        token, inputs: [...row.checks].filter(([, check]) => check.checked).map(([input]) => input),
        settings: {
          mode: row.mode.value, idleState: row.idle.value,
          delayMilliseconds: row.mode.value === "Monostable" ? row.delay.valueAsNumber : row.savedBistableDelay
        }
      }))
    };
    saving = true;
    const editable = [...form.querySelectorAll("input:enabled, select:enabled, #io-reload")];
    editable.forEach(control => { control.disabled = true; });
    updateDraftState();
    try {
      render(await request("", draft));
      report("Input / Output settings saved.");
      poll();
    } catch (error) {
      report(error.message, true);
    } finally {
      editable.forEach(control => { control.disabled = false; });
      saving = false;
      updateDraftState();
    }
  });

  get("reload").addEventListener("click", reload);
  window.addEventListener("beforeunload", event => {
    if (!dirty) return;
    event.preventDefault();
    event.returnValue = "";
  });
  window.addEventListener("pagehide", () => {
    visible = false;
    clearTimeout(timer);
    polling?.abort();
  });
  window.addEventListener("pageshow", event => {
    if (event.persisted) {
      visible = true;
      poll();
    }
  });
  reload();
})();
