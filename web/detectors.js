"use strict";
(() => {
  const el = (id) => document.getElementById(id);
  const canvas = el("detector-scene");
  const ctx = canvas.getContext("2d");
  const clone = (value) => structuredClone(value);
  const truth = (value) => value === true || value === "true";
  const label = (key) => key.replace(/^tt:/, "").replace(/([a-z])([A-Z])/g, "$1 $2");
  let data = null, selected = null, draft = null, previous = null;
  let configuration = null, editing = false, saving = false, loading = false;
  let handles = [], dragged = null;
  let loadDone = Promise.resolve();
  let customRevision = "", customTopicMode = "select";

  function node(tag, text, className) {
    const item = document.createElement(tag);
    if (text !== undefined) item.textContent = String(text);
    if (className) item.className = className;
    return item;
  }
  function message(text, error = false) {
    el("detector-message").textContent = text;
    el("detector-message").className = `notice ${error ? "error" : ""}`;
    el("detector-message").hidden = !text;
  }
  const errorDialog = el("config-error-dialog");
  let errorReturnFocus = null;
  function validationPopup(summary, issues = []) {
    if (!errorDialog.open) errorReturnFocus = document.activeElement;
    el("config-error-summary").textContent = summary;
    const details = el("config-error-details");
    details.replaceChildren();
    for (const issue of issues) {
      const row = node("li");
      row.append(node("strong", `${issue.file || "Settings"} · ${issue.path || "/"}`, "mono"),
        node("p", issue.message || "Invalid value"));
      details.append(row);
    }
    details.hidden = !issues.length;
    if (!errorDialog.open) errorDialog.showModal();
  }
  errorDialog.addEventListener("close", () => {
    if (errorReturnFocus?.isConnected) errorReturnFocus.focus();
  });

  function button(text, callback, kind = "secondary") {
    const item = node("button", text, `button ${kind}`);
    item.type = "button";
    item.addEventListener("click", callback);
    return item;
  }
  async function change(command) {
    if (saving) return;
    saving = true;
    const sourceFocus = document.activeElement;
    el("detector-settings").inert = true;
    el("detector-catalog").inert = true;
    try {
      const response = await window.adminFetch("/admin/api/detectors", {
        method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "detectors"},
        body: JSON.stringify(command), signal: AbortSignal.timeout(10000)
      });
      const result = await response.json();
      if (!response.ok) {
        const errors = {InvalidRule: "Invalid rule settings: check geometry, coordinate ranges and parameter values", DetectorDisabled: "Enable the detector, its rule and the rule engine before running it", DetectorUnavailable: "The detector is unavailable", ConfigFileChanged: "event.config changed externally. Restart the application to reload it before saving detector settings", SettingsChanged: "Settings changed in another client. Refresh before editing", TooManyRules: "The limit of four rules has been reached", RuleAlreadyExistent: "A rule with this name already exists", RuleNotExistent: "The rule no longer exists", ConfigurationConflict: "The rule could not be saved; check configuration access and application logs"};
        const failure = new Error(result.message || errors[result.error] || result.error || `HTTP ${response.status}`);
        failure.issues = Array.isArray(result.validation_errors) ? result.validation_errors : [];
        throw failure;
      }
      editing = false;
      if (command.action.startsWith("custom_")) {
        selected = command.action === "custom_delete" ? null : {custom: command.id};
      } else if (command.action === "delete") selected = null;
      else if (command.action === "create" || command.action === "modify") selected = {configuration: command.configuration, name: command.name, creating: false};
      draft = null;
      el("detector-settings").replaceChildren(node("p", "Reloading current settings…"));
      draw();
      if (await load(true)) {
        const status = command.action === "custom_run" ? "Custom event published." :
          command.action === "manual" ? "Detector ran once. Events depend on the current rule conditions and state." :
          "Detector settings updated.";
        message(status);
      }
    } catch (error) {
      message(`${error.message}. Changes were not confirmed. Refresh and inspect current settings before retrying.`, true);
      validationPopup(error.message, error.issues);
      errorReturnFocus = sourceFocus;
    } finally {
      saving = false;
      el("detector-settings").inert = false;
      el("detector-catalog").inert = false;
    }
  }
  function toggle(text, checked, command) {
    const wrapper = node("label", undefined, "detector-toggle");
    const input = node("input");
    input.type = "checkbox";
    input.checked = truth(checked);
    input.addEventListener("change", () => {
      const next = input.checked;
      input.checked = !next;
      if (!mayLeave()) return;
      change({...command, enabled: next});
    });
    wrapper.append(input, node("span", text));
    return wrapper;
  }
  function mayLeave() {
    return !editing || window.confirm("Discard unsaved detector changes?");
  }
  function detectorButton(text, enabled, callback) {
    const item = button(text, callback, truth(enabled) ? "detector-enabled" : "detector-disabled");
    item.title = `${text}: ${truth(enabled) ? "enabled" : "disabled"}`;
    item.setAttribute("aria-label", item.title);
    return item;
  }
  function manualButton(id, enabled, available, scope = {}) {
    const item = button("Run detector once", () => change({action: "manual", id, ...scope}));
    item.classList.add("manual-generate");
    item.disabled = !enabled || !truth(available) || editing;
    item.dataset.allowed = String(enabled && truth(available));
    item.title = "Runs one simulation step using the same method as the automatic timer. Rule conditions determine whether events are emitted. Save pending changes first.";
    return item;
  }
  function invalidPopup(event) {
    event.preventDefault();
    if (!errorDialog.open) {
      validationPopup("Check the setting before saving.", [{file: "Settings", path: (draft ? "/rule/" : "/") + (event.target.dataset.validationPath || ""), message: event.target.validationMessage || "Invalid value"}]);
      errorReturnFocus = event.target;
    }
  }
  let selectedSource = "";
  function scopedFamily(id, source) {
    return (data.scoped_families || []).find((item) => item.id === id && item.source === source) ||
      data.families.find((item) => item.id === id);
  }
  function showSettings(item, family = false) {
    selected = family ? {family: item.id, source: item.source} : {simple: item.id, source: item.source};
    draft = null; previous = null; editing = false;
    el("detector-selected-title").textContent = label(item.id);
    const form = node("form", undefined, "detector-form");
    form.addEventListener("invalid", invalidPopup, true);
    const values = {}, revision = data.event_revision;
    for (const key of ["Enabled", "AutoGenerateEvents", "EventGenerationTimeout"]) {
      const wrapper = node("label", key === "EventGenerationTimeout" ? "Event generation timeout (seconds)" : key === "AutoGenerateEvents" ? "Auto generate events" : "Enabled");
      const input = node("input");
      input.dataset.validationPath = `${item.id}/${key}`;
      if (key === "EventGenerationTimeout") {
        input.type = "number"; input.min = "1"; input.max = "2147483647"; input.step = "1"; input.required = true;
        input.value = item.settings[key]; values[key] = Number(input.value);
      } else {
        input.type = "checkbox"; input.checked = truth(item.settings[key]); values[key] = input.checked;
      }
      input.addEventListener("input", () => {
        values[key] = input.type === "checkbox" ? input.checked : Number(input.value);
        dirty();
      });
      wrapper.append(input); form.append(wrapper);
    }
    const readonly = node("dl", undefined, "key-values");
    for (const [key, value] of Object.entries(item.settings)) {
      if (!(key in values)) readonly.append(node("dt", `${label(key)} (read-only)`), node("dd", value));
    }
    if (readonly.children.length) form.append(readonly);
    if (family) form.append(node("p", "These settings apply to this detector type on the selected channel. The rule engine must also be enabled.", "table-note"));
    const actions = node("div", undefined, "dialog-actions");
    const save = node("button", "Save changes", "button secondary"); save.type = "submit";
    actions.append(save, manualButton(item.id, truth(item.enabled) && (!family || truth(data.rules_enabled)), item.manual_available, {source: item.source}));
    form.append(actions);
    form.addEventListener("submit", (event) => {
      event.preventDefault(); change({action: "settings", id: item.id, source: item.source, settings: values, revision});
    });
    el("detector-settings").replaceChildren(form);
    draw();
  }
  function showSimple(item) { showSettings(item); }
  function showParent() {
    selected = {parent: true}; draft = null; editing = false;
    el("detector-selected-title").textContent = "Rule engine";
    el("detector-settings").replaceChildren(
      toggle("Enabled", data.rules_enabled, {action: "detector", id: "rules"}),
      node("p", "Enables or disables all rule-based detectors. Select a detector type to configure its timer, or a rule to edit its parameters.", "table-note"));
    draw();
  }
  function simpleDetectors() {
    if (!data.channel_sources?.length) return data.simple;
    return data.scoped_simple.filter((item) => item.source === selectedSource);
  }
  function catalog() {
    const target = el("detector-catalog");
    const firstRender = !target.children.length;
    const opened = new Set([...target.querySelectorAll("details[open]")].map((item) => item.dataset.key));
    target.replaceChildren();
    const sources = data.channel_sources?.length ? data.channel_sources.map(({ token }) => token) : [...new Set(data.configurations.map((item) => item.source).filter(Boolean))];
    if (!sources.includes(selectedSource)) selectedSource = sources[0] || "";
    if (sources.length) {
      const title = node("label", "Channel source");
      const select = node("select"); select.id = "detector-channel";
      for (const source of sources) {
        const choice = node("option", source); choice.value = source; select.append(choice);
      }
      select.value = selectedSource;
      select.addEventListener("change", () => {
        if (!mayLeave()) { select.value = selectedSource; return; }
        selectedSource = select.value; selected = null; draft = null; editing = false;
        el("detector-settings").replaceChildren(node("p", "Select a detector or rule."));
        catalog(); draw();
      });
      title.append(select); target.append(title);
    }
    target.append(node("h3", "Built-in detectors"));
    for (const item of simpleDetectors()) {
      const row = node("div", undefined, "detector-row");
      row.append(detectorButton(label(item.id), item.enabled, () => {
        if (!mayLeave()) return;
        showSimple(item);
      }));
      target.append(row);
    }
    target.append(node("h3", "Custom detectors"));
    for (const item of data.custom_detectors) {
      const row = node("div", undefined, "detector-row");
      row.append(detectorButton(item.definition.Name, item.enabled, () => {
        if (mayLeave()) openCustom(item);
      }));
      target.append(row);
    }
    target.append(button("Create custom detector", () => { if (mayLeave()) openCustom(); }));
    target.append(node("h3", "Rule-based analytics"), detectorButton("Rule engine", data.rules_enabled, () => { if (mayLeave()) showParent(); }));
    for (const cfg of data.configurations.filter((item) => !selectedSource || item.source === selectedSource)) {
      const group = node("div", undefined, "detector-rule-group");
      group.append(node("h4", cfg.name), node("p", cfg.token, "muted mono"));
      for (const {id} of data.families) {
        const family = scopedFamily(id, cfg.source);
        if (!cfg.templates.some((rule) => rule.Type === family.id)) continue;
        const rules = cfg.rules.filter((rule) => rule.Type === family.id);
        const details = node("details");
        details.dataset.key = `${cfg.token}|${family.id}`;
        details.open = opened.has(details.dataset.key) || (firstRender && rules.length > 0);
        details.append(node("summary", `${label(family.id)} (${rules.length})`));
        details.append(node("p", `Synthetic interval: ${family.interval_seconds} s`, "table-note"));
        details.append(detectorButton("Detector settings", truth(family.enabled) && truth(data.rules_enabled), () => { if (mayLeave()) showSettings(family, true); }));
        for (const rule of rules) {
          const row = node("div", undefined, "detector-row");
          row.append(detectorButton(rule.Name, truth(rule.enabled) && truth(family.enabled) && truth(data.rules_enabled), () => { if (mayLeave()) openRule(cfg, rule, false); }));
          details.append(row);
        }
        details.append(button("Create rule", () => {
          const template = cfg.templates.find((rule) => rule.Type === family.id);
          if (!template) { message("This configuration has no compatible video source.", true); return; }
          if (mayLeave()) openRule(cfg, template, true);
        }));
        group.append(details);
      }
      target.append(group);
    }
    target.append(node("p", `Maximum ${data.max_rules} rules per analytics configuration.`, "table-note"));
  }
  function openRule(cfg, rule, creating) {
    configuration = cfg;
    selected = {configuration: cfg.token, name: rule.Name, creating, enabled: truth(rule.enabled)};
    previous = clone(rule);
    delete previous.enabled;
    draft = clone(previous);
    editing = creating;
    renderEditor();
  }
  function dirty() { editing = true; document.querySelectorAll(".manual-generate").forEach((item) => { item.disabled = true; }); message("Unsaved changes. Save to apply detector settings."); draw(); }
  function geometryPaths(value, path = []) {
    const result = [];
    if (Array.isArray(value) && value.length && value.every((point) => point && "x" in point && "y" in point)) {
      result.push({path, points: value, open: path.includes("Segments") || path.includes("SnapLine")});
    } else if (value && typeof value === "object") {
      for (const [key, child] of Object.entries(value)) result.push(...geometryPaths(child, [...path, key]));
    }
    return result;
  }
  function screen(point) {
    const bounds = configuration.bounds;
    if (draft.Type === "tt:MotionRegionDetector") {
      return [(Number(point.x) - Number(bounds.x)) / Number(bounds.width) * canvas.width,
        (Number(point.y) - Number(bounds.y)) / Number(bounds.height) * canvas.height];
    }
    return [(Number(point.x) + 1) / 2 * canvas.width, (1 - Number(point.y)) / 2 * canvas.height];
  }
  function draw() {
    const custom = Boolean(selected?.custom);
    canvas.hidden = custom;
    el("detector-coordinate-note").hidden = custom;
    el("detector-scene-tag").hidden = custom;
    if (custom) return;
    ctx.fillStyle = "#243c4b";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.fillStyle = "#bdcbd1";
    ctx.font = "18px system-ui";
    ctx.fillText("SIMULATED FRAME", 22, 34);
    handles = [];
    if (!draft) {
      el("detector-coordinate-note").textContent = "No geometric settings for this detector. The scene is schematic, not live video.";
      return;
    }
    const geometries = geometryPaths(draft);
    geometries.forEach((shape, index) => {
      const color = ["#64e2ca", "#ffd48b", "#8cc8ff"][index % 3];
      const points = shape.points.map(screen);
      ctx.beginPath();
      points.forEach(([x, y], i) => { if (i) ctx.lineTo(x, y); else ctx.moveTo(x, y); });
      if (!shape.open) ctx.closePath();
      ctx.strokeStyle = color; ctx.lineWidth = 3; ctx.stroke();
      if (!shape.open) { ctx.fillStyle = `${color}30`; ctx.fill(); }
      points.forEach(([x, y], i) => {
        ctx.beginPath(); ctx.arc(x, y, 7, 0, Math.PI * 2); ctx.fillStyle = color; ctx.fill();
        ctx.fillText(String(i + 1), x + 11, Math.max(20, y - 11));
        handles.push({x, y, point: shape.points[i]});
      });
      if (shape.open && points.length > 1) {
        const [a, b] = points;
        const angle = Math.atan2(b[1] - a[1], b[0] - a[0]);
        const x = (a[0] + b[0]) / 2, y = (a[1] + b[1]) / 2;
        ctx.save(); ctx.translate(x, y); ctx.rotate(angle);
        ctx.beginPath(); ctx.moveTo(-8, -8); ctx.lineTo(8, 0); ctx.lineTo(-8, 8);
        ctx.strokeStyle = color; ctx.stroke(); ctx.restore();
      }
    });
    el("detector-coordinate-note").textContent = draft.Type === "tt:MotionRegionDetector"
      ? `Pixel coordinates within source bounds (${configuration.bounds.width} × ${configuration.bounds.height}). Drag vertices or edit coordinates below.`
      : geometries.length ? "Normalized coordinates: x −1…1 left to right; y −1…1 bottom to top. Drag vertices or edit coordinates below. Arrows show vertex order; Direction selects the crossing side."
        : "This rule has no geometric parameters. The scene is schematic, not live video.";
  }
  function field(parent, key, value, path) {
    if (Array.isArray(value)) {
      if (value.length && value.every((p) => p && "x" in p && "y" in p)) {
        const box = node("fieldset", undefined, "detector-points");
        box.append(node("legend", path.join(" / ")));
        value.forEach((point, i) => {
          const row = node("div", undefined, "detector-point");
          row.append(node("span", `Vertex ${i + 1}`));
          for (const axis of ["x", "y"]) {
            const wrapper = node("label", axis);
            const input = node("input"); input.type = "number"; input.step = "any"; input.value = point[axis];
            input.dataset.validationPath = [...path, String(i), axis].join("/");
            input.addEventListener("input", () => { point[axis] = input.value; dirty(); });
            wrapper.append(input); row.append(wrapper);
          }
          row.append(button("Remove", () => {
            const minimum = path.includes("Segments") || path.includes("SnapLine") ? 2 : 3;
            if (value.length <= minimum) { message(`At least ${minimum} vertices are required.`, true); return; }
            value.splice(i, 1); dirty(); renderEditor();
          }));
          box.append(row);
        });
        box.append(button("Add vertex", () => {
          if (value.length >= 8) { message("A polygon or line supports at most eight vertices.", true); return; }
          const a = value[value.length - 1], b = value.length > 1 ? value[0] : a;
          value.push({x: String((Number(a.x) + Number(b.x)) / 2), y: String((Number(a.y) + Number(b.y)) / 2)});
          dirty(); renderEditor();
        }));
        return box;
      }
      if (value.some(Array.isArray)) {
        const box = node("fieldset"); box.append(node("legend", label(key)));
        value.forEach((line, i) => { box.append(field(value, String(i), line, [...path, String(i)]), button(`Remove line ${i + 1}`, () => {
          if (value.length <= 1) { message("At least one polyline is required.", true); return; }
          value.splice(i, 1); dirty(); renderEditor();
        })); });
        box.append(button("Add line", () => {
          if (value.length >= 4) { message("At most four polylines are supported.", true); return; }
          value.push([{x: "-0.5", y: "-1"}, {x: "-0.5", y: "1"}]); dirty(); renderEditor(); }));
        return box;
      }
      const wrapper = node("label", `${label(key)} (JSON array)`);
      const input = node("textarea"); input.value = JSON.stringify(value); input.rows = 2;
      input.dataset.validationPath = path.join("/");
      input.addEventListener("input", dirty);
      input.addEventListener("change", () => {
        try { const parsed = JSON.parse(input.value); if (!Array.isArray(parsed)) throw new Error(); parent[key] = parsed; input.setCustomValidity(""); dirty(); }
        catch { input.setCustomValidity("Enter a valid JSON array."); }
      });
      wrapper.append(input); return wrapper;
    }
    if (value && typeof value === "object") {
      const box = node("fieldset"); box.append(node("legend", label(key)));
      for (const [child, content] of Object.entries(value)) box.append(field(value, child, content, [...path, child]));
      return box;
    }
    const wrapper = node("label", label(key));
    let input;
    if (key === "Direction") {
      input = node("select"); for (const option of ["Any", "Left", "Right"]) input.append(node("option", option));
      input.value = value;
    } else {
      input = node("input");
      input.type = ["Armed", "PassAllPolylines"].includes(key) ? "checkbox" : "text";
      if (input.type === "checkbox") input.checked = truth(value); else input.value = value;
    }
    input.dataset.validationPath = path.join("/");
    if (key === "Name") { input.required = true; input.maxLength = 256; input.readOnly = !selected.creating; }
    input.addEventListener("input", () => { parent[key] = input.type === "checkbox" ? String(input.checked) : input.value; dirty(); });
    wrapper.append(input); return wrapper;
  }
  function renderEditor() {
    el("detector-selected-title").textContent = selected.creating ? "Create analytics rule" : draft.Name;
    const form = node("form", undefined, "detector-form");
    form.addEventListener("invalid", invalidPopup, true);
    if (!selected.creating) {
      const family = scopedFamily(draft.Type, configuration.source);
      form.append(toggle("Enabled", selected.enabled, {action: "toggle", configuration: configuration.token, name: draft.Name}),
        node("p", `Auto generate events: ${truth(family.settings.AutoGenerateEvents) ? "on" : "off"} · Event generation timeout: ${family.interval_seconds} s (this channel).`, "table-note"),
        button("Edit detector settings", () => { if (mayLeave()) showSettings(family, true); }),
        manualButton(draft.Type, selected.enabled && truth(family.enabled) && truth(data.rules_enabled), family.manual_available, {configuration: configuration.token, name: draft.Name, source: configuration.source}));
    }
    const typeLabel = node("label", "Rule type"); const select = node("select");
    for (const item of configuration.templates) { const option = node("option", label(item.Type)); option.value = item.Type; select.append(option); }
    select.value = draft.Type;
    select.addEventListener("change", () => {
      const name = draft.Name; draft = clone(configuration.templates.find((t) => t.Type === select.value)); draft.Name = name; dirty(); renderEditor();
    });
    typeLabel.append(select); form.append(typeLabel);
    for (const [key, value] of Object.entries(draft)) {
      if (key === "Type") continue;
      if (key === "ResetTime" && value === "") draft[key] = [];
      form.append(field(draft, key, draft[key], [key]));
    }
    if (draft.Type === "tt:LicensePlateRecognition") {
      for (const key of ["Region", "SnapLine"]) {
        if (!(key in draft)) form.append(button(`Add ${label(key)}`, () => {
          draft[key] = key === "Region" ? [{x: "-0.8", y: "-0.8"}, {x: "0.8", y: "-0.8"}, {x: "0.8", y: "0.8"}, {x: "-0.8", y: "0.8"}] : [{x: "0", y: "-1"}, {x: "0", y: "1"}]; dirty(); renderEditor();
        }));
        else form.append(button(`Remove ${label(key)}`, () => { delete draft[key]; dirty(); renderEditor(); }));
      }
    }
    const actions = node("div", undefined, "dialog-actions");
    const save = node("button", selected.creating ? "Create rule" : "Save changes", "button secondary"); save.type = "submit";
    actions.append(save, button("Cancel edits", () => { editing = false; selected = null; draft = null; load(true); }));
    if (!selected.creating) actions.append(button("Delete rule", () => {
      if (window.confirm(`Delete rule “${previous.Name}”?`)) change({action: "delete", configuration: configuration.token, name: previous.Name, previous});
    }, "danger"));
    form.append(actions);
    form.addEventListener("submit", (event) => {
      event.preventDefault();
      change({action: selected.creating ? "create" : "modify", configuration: configuration.token, name: draft.Name, rule: draft, previous});
    });
    el("detector-settings").replaceChildren(form);
    draw();
  }
  function position(event) {
    const rect = canvas.getBoundingClientRect();
    return [(event.clientX - rect.left) / rect.width * canvas.width, (event.clientY - rect.top) / rect.height * canvas.height];
  }
  canvas.addEventListener("pointerdown", (event) => {
    if (!draft || saving) return;
    const [x, y] = position(event);
    dragged = handles.find((handle) => Math.hypot(handle.x - x, handle.y - y) < 20)?.point;
    if (dragged) { canvas.setPointerCapture(event.pointerId); event.preventDefault(); }
  });
  canvas.addEventListener("pointermove", (event) => {
    if (!dragged) return;
    const [x, y] = position(event);
    const nx = Math.max(0, Math.min(1, x / canvas.width)), ny = Math.max(0, Math.min(1, y / canvas.height));
    const pixel = draft.Type === "tt:MotionRegionDetector", bounds = configuration.bounds;
    dragged.x = String(Number((pixel ? Number(bounds.x) + nx * Number(bounds.width) : nx * 2 - 1).toFixed(4)));
    dragged.y = String(Number((pixel ? Number(bounds.y) + ny * Number(bounds.height) : 1 - ny * 2).toFixed(4)));
    dirty();
  });
  function endDrag() { if (dragged) { dragged = null; renderEditor(); } }
  canvas.addEventListener("pointerup", endDrag);
  canvas.addEventListener("pointercancel", endDrag);
  function openCustom(item) {
    const id = item?.definition.Id || Array.from(crypto.getRandomValues(new Uint8Array(16)),
      (byte) => byte.toString(16).padStart(2, "0")).join("");
    selected = {custom: id, creating: !item};
    draft = item ? clone(item.definition) : {
      Id: id, Name: "", ParentTopic: "", EventName: "",
      Enabled: true, AutoGenerateEvents: false, EventGenerationTimeout: "30", Source: [], Data: []
    };
    draft.Source ??= [];
    draft.Data ??= [];
    customRevision = data.event_revision;
    customTopicMode = draft.ParentTopic && !data.custom_parents.includes(draft.ParentTopic) ? "manual" : "select";
    editing = false;
    renderCustom(item);
  }

  function customPreview(parent, name) {
    if (!parent || !name) return "";
    const aliases = data.custom_topic_aliases;
    const prefix = data.custom_topic_prefix;
    let namespace = prefix;
    const path = parent.split("/").map((segment, index) => {
      const colon = segment.indexOf(":");
      if (colon < 0) return index === 0 ? `${prefix}:${segment}` : segment;
      namespace = Object.hasOwn(aliases, segment.slice(0, colon)) ? aliases[segment.slice(0, colon)] : "";
      return namespace ? `${namespace}:${segment.slice(colon + 1)}` : "";
    });
    if (path.some((part) => !part)) return "Check the parent topic path and namespace prefix.";
    return `${path.join("/")}/${namespace === prefix ? "" : `${prefix}:`}${name}`;
  }

  function customInput(container, text, value, update, options = {}) {
    const wrapper = node("label", text);
    const input = node(options.textarea ? "textarea" : "input");
    if (options.type) input.type = options.type;
    input.dataset.validationPath = options.path || text;
    if (input.type === "checkbox") input.checked = truth(value);
    else input.value = value ?? "";
    if (options.required) input.required = true;
    if (options.min !== undefined) input.min = options.min;
    if (options.max !== undefined) input.max = options.max;
    if (options.step !== undefined) input.step = options.step;
    input.addEventListener("input", () => {
      update(input.type === "checkbox" ? input.checked : input.value);
      dirty();
    });
    wrapper.append(input);
    container.append(wrapper);
    return input;
  }

  function customSelect(container, text, choices, value, update) {
    const wrapper = node("label", text);
    const input = node("select");
    input.dataset.validationPath = text;
    for (const [key, title] of choices) {
      const option = node("option", title);
      option.value = key;
      input.append(option);
    }
    input.value = value;
    input.addEventListener("change", () => { dirty(); update(input.value); });
    wrapper.append(input);
    container.append(wrapper);
    return input;
  }

  const sourceKinds = [["fixed", "Fixed text"], ["channel", "Channel"], ["videoSource", "Video source"],
    ["analytics", "Analytics configuration"], ["rule", "Analytics rule"]];
  const dataTypes = [["int", "Integer"], ["double", "Double"], ["boolean", "Boolean"], ["string", "String"]];
  const sourceKey = (field) => JSON.stringify([field.Value, field.VideoSource || "", field.Configuration || ""]);
  const defaultValue = (type) => type === "boolean" ? "false" : type === "string" ? "" : "0";
  function setValueMode(field, mode) {
    delete field.Value;
    delete field.Min;
    delete field.Max;
    delete field.Values;
    field.Mode = mode;
    if (mode === "fixed") field.Value = defaultValue(field.Type);
    if (mode === "range") field.Min = field.Max = "0";
    if (mode === "set") field.Values = [defaultValue(field.Type)];
  }
  function customValue(container, text, type, value, update) {
    if (type === "boolean") {
      customSelect(container, text, [["false", "False"], ["true", "True"]],
        value === "1" || truth(value) ? "true" : "false", update);
      return;
    }
    const options = type === "string" ? {textarea: true} : {type: "number", required: true,
      step: type === "int" ? "1" : "any", min: type === "int" ? "-2147483648" : undefined,
      max: type === "int" ? "2147483647" : undefined};
    customInput(container, text, type === "string" ? value : value.replace(/^\+/, ""), update, options);
  }
  function renderCustom(item) {
    el("detector-selected-title").textContent = selected.creating ? "New custom detector" : draft.Name;
    const form = node("form", undefined, "detector-form");
    form.addEventListener("invalid", invalidPopup, true);
    const rerender = () => renderCustom(item);
    const preview = node("output", "", "mono");
    preview.setAttribute("aria-label", "Resolved topic");
    const showPreview = () => { preview.textContent = customPreview(draft.ParentTopic, draft.EventName); };
    const field = (key, text, options) => customInput(form, text, draft[key], (value) => {
      draft[key] = value;
      showPreview();
    }, {path: key, ...options});
    field("Name", "Name", {required: true});
    customSelect(form, "Parent topic entry", [["select", "Choose a branch"], ["manual", "Enter a path"]],
      customTopicMode, (value) => { customTopicMode = value; rerender(); });
    if (customTopicMode === "manual") field("ParentTopic", "Parent topic", {required: true});
    else {
      const parents = [...data.custom_parents];
      if (draft.ParentTopic && !parents.includes(draft.ParentTopic)) parents.push(draft.ParentTopic);
      const picker = customSelect(form, "Parent topic", [["", "Select a branch"], ...parents.map((path) => [path, path])],
        draft.ParentTopic, (value) => { draft.ParentTopic = value; showPreview(); });
      picker.required = true;
    }
    field("EventName", "Event name", {required: true});
    showPreview(); form.append(preview);
    field("Enabled", "Enabled", {type: "checkbox"});
    field("AutoGenerateEvents", "Auto generate events", {type: "checkbox"});
    field("EventGenerationTimeout", "Event generation timeout (seconds)",
      {type: "number", min: "1", max: "2147483647", step: "1", required: true});

    for (const list of ["Source", "Data"]) {
      form.append(node("h3", list));
      for (const [index, entry] of draft[list].entries()) {
        const row = node("fieldset", undefined, "detector-form");
        row.append(node("legend", `${list} field ${index + 1}`));
        customInput(row, "Field name", entry.Name, (value) => { entry.Name = value; },
          {required: true, path: `${list}/${index}/Name`});
        if (list === "Source") {
          customSelect(row, "Source kind", sourceKinds, entry.Kind, (value) => {
            entry.Kind = value; entry.Value = "";
            delete entry.VideoSource; delete entry.Configuration;
            rerender();
          });
          if (entry.Kind === "fixed")
            customInput(row, "Value", entry.Value, (value) => { entry.Value = value; }, {textarea: true});
          else {
            const choices = data.custom_sources.filter((option) => option.Kind === entry.Kind);
            const key = sourceKey(entry);
            const missing = entry.Value && !choices.some((option) => sourceKey(option) === key);
            const entries = [["", "Select a source"], ...choices.map((option) => [sourceKey(option), option.label])];
            if (missing) entries.push([key, `Unavailable: ${entry.Value}`]);
            const picker = customSelect(row, "Source identity", entries, entry.Value ? key : "", (value) => {
              const binding = choices.find((option) => sourceKey(option) === value);
              delete entry.VideoSource; delete entry.Configuration;
              entry.Value = binding?.Value || "";
              if (binding?.VideoSource) entry.VideoSource = binding.VideoSource;
              if (binding?.Configuration) entry.Configuration = binding.Configuration;
              rerender();
            });
            picker.required = true;
            if (missing) row.append(node("p", "This source is unavailable. Select an active source.", "notice error"));
          }
        } else {
          customSelect(row, "Type", dataTypes, entry.Type, (value) => {
            entry.Type = value; setValueMode(entry, "fixed"); rerender();
          });
          const numeric = entry.Type === "int" || entry.Type === "double";
          const mode = numeric ? ["range", "Random range"] : ["set", "Random allowed value"];
          customSelect(row, "Value mode", [["fixed", "Fixed value"], mode], entry.Mode, (value) => {
            setValueMode(entry, value); rerender();
          });
          if (entry.Mode === "fixed") customValue(row, "Value", entry.Type, entry.Value, (value) => { entry.Value = value; });
          if (entry.Mode === "range") {
            customValue(row, "Minimum", entry.Type, entry.Min, (value) => { entry.Min = value; });
            customValue(row, "Maximum", entry.Type, entry.Max, (value) => { entry.Max = value; });
          }
          if (entry.Mode === "set") {
            for (const [position, value] of entry.Values.entries()) {
              customValue(row, "Allowed value", entry.Type, value, (next) => { entry.Values[position] = next; });
              if (entry.Values.length > 1) row.append(button("Remove value", () => {
                dirty(); entry.Values.splice(position, 1); rerender();
              }));
            }
            row.append(button("Add allowed value", () => {
              dirty(); entry.Values.push(defaultValue(entry.Type)); rerender();
            }));
          }
        }
        row.append(button(`Remove ${list.toLowerCase()} field`, () => {
          dirty(); draft[list].splice(index, 1); rerender();
        }));
        form.append(row);
      }
      form.append(button(`Add ${list.toLowerCase()} field`, () => {
        dirty();
        draft[list].push(list === "Source" ? {Name: "", Kind: "fixed", Value: ""} :
          {Name: "", Type: "string", Mode: "fixed", Value: ""});
        rerender();
      }));
    }

    for (const issue of item?.validation_errors || [])
      form.append(node("p", `${issue.path}: ${issue.message}`, "notice error"));
    if (editing && customRevision !== data.event_revision) {
      form.append(node("p", "Detector settings changed while this draft was open. Review the saved settings before applying the draft.", "notice error"));
      if (item || selected.creating) form.append(button("Use current revision", () => {
        if (window.confirm("Apply this draft over the current detector settings?")) {
          customRevision = data.event_revision;
          rerender();
        }
      }));
    }

    const actions = node("div", undefined, "dialog-actions");
    const save = node("button", "Save changes", "button secondary"); save.type = "submit";
    actions.append(save);
    if (item) {
      const run = button("Run custom detector once", () => change({action: "custom_run", id: selected.custom}));
      run.classList.add("manual-generate");
      run.disabled = !item.enabled || Boolean(item.validation_errors?.length) || editing;
      run.dataset.allowed = String(item.enabled && !item.validation_errors?.length);
      actions.append(run, button("Delete custom detector", () => {
        if (mayLeave() && window.confirm(`Delete ${item.definition.Name}?`))
          change({action: "custom_delete", id: selected.custom, revision: customRevision});
      }));
    }
    form.append(actions);
    form.addEventListener("submit", (event) => {
      event.preventDefault();
      change({action: selected.creating ? "custom_create" : "custom_update", id: selected.custom,
        definition: draft, revision: customRevision});
    });
    el("detector-settings").replaceChildren(form);
    draw();
  }

  async function load(force = false) {
    if (loading) { if (force) { await loadDone; return load(true); } return; }
    if (!force && (editing || saving || document.hidden)) return;
    loading = true;
    let finish;
    loadDone = new Promise((resolve) => { finish = resolve; });
    try {
      const response = await window.adminFetch("/admin/api/detectors", {cache: "no-store", signal: AbortSignal.timeout(5000)});
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      data = await response.json(); catalog();
      if (selected?.simple) showSimple(simpleDetectors().find((item) => item.id === selected.simple));
      if (selected?.family) showSettings(scopedFamily(selected.family, selected.source), true);
      if (selected?.parent) showParent();
      if (selected?.custom) {
        const item = data.custom_detectors.find((entry) => entry.definition.Id === selected.custom);
        if (editing || selected.creating) renderCustom(item);
        else if (item) openCustom(item);
        else { selected = null; draft = null; }
      }
      if (selected?.configuration && !editing) {
        const cfg = data.configurations.find((item) => item.token === selected.configuration);
        const rule = cfg?.rules.find((item) => item.Name === selected.name);
        if (rule) openRule(cfg, rule, false); else { selected = null; draft = null; }
      }
      if (!selected) { el("detector-selected-title").textContent = "Select a detector or rule"; el("detector-settings").replaceChildren(node("p", "Select a built-in detector, custom detector, or analytics rule.")); draw(); }
      if (!editing) message("");
      return true;
    } catch (error) { message(`Detector settings unavailable: ${error.message}. Displayed values may be stale.`, true); return false; }
    finally { loading = false; finish(); }
  }
  el("detector-refresh").addEventListener("click", () => {
    if (selected?.custom && editing) load(true);
    else if (mayLeave()) { editing = false; load(true); }
  });
  window.addEventListener("beforeunload", (event) => { if (editing) { event.preventDefault(); event.returnValue = ""; } });
  draw(); load();
  const poll = setInterval(() => load(), 5000);
  window.addEventListener("pagehide", () => clearInterval(poll));
})();
