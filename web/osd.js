"use strict";
(() => {
  const $ = id => document.getElementById(id);
  const channel = $("osd-channel");
  const source = $("osd-source");
  const form = $("osd-form");
  const settings = $("osd-settings");
  const labels = {
    Plain: "Plain text", Date: "Date", Time: "Time", DateAndTime: "Date and time", Image: "Image",
    UpperLeft: "Upper left", UpperRight: "Upper right", LowerLeft: "Lower left", LowerRight: "Lower right",
    Custom: "Custom", PtzCoordinates: "PTZ coordinates", PtzOperation: "PTZ operation",
    Channel: "Channel", Stream: "Stream"
  };
  const display = value => Object.hasOwn(labels, value) ? labels[value] : value;
  let channels = [], channelToken = "", sourceToken = "", state, draft;
  let busy = false, conflict = false;

  function node(tag, text, className) {
    const element = document.createElement(tag);
    if (text !== undefined) element.textContent = text;
    if (className) element.className = className;
    return element;
  }

  function button(text, onClick) {
    const element = node("button", text, "button secondary");
    element.type = "button";
    element.addEventListener("click", onClick);
    return element;
  }

  function notice(text, error = false) {
    const status = $("osd-status");
    status.textContent = text;
    status.className = error ? "notice error" : "notice";
    status.hidden = !text;
  }

  async function request(sourceToken, command) {
    const url = new URL("/admin/api/osd", location.href);
    if (sourceToken && !command) url.searchParams.set("source", sourceToken);
    const options = {signal: AbortSignal.timeout(15000)};
    if (command) Object.assign(options, {
      method: "POST",
      headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "osd"},
      body: JSON.stringify(command)
    });
    const response = await window.adminFetch(url, options);
    const data = await response.json();
    if (!response.ok) {
      const error = new Error(data.error || "OSD settings are unavailable");
      error.code = data.code;
      throw error;
    }
    return data;
  }

  function selectOptions(select, items, selected, label = display) {
    select.replaceChildren(...items.map(value => new Option(label(value), value)));
    if (items.includes(selected)) select.value = selected;
  }

  function updateButtons() {
    channel.disabled = busy || !channels.length;
    source.disabled = busy || !source.options.length;
    $("osd-refresh").disabled = busy;
    $("osd-add").disabled = busy || !state || state.usage.total >= state.options.limits.total;
    $("osd-review").disabled = busy;
    settings.disabled = busy;
    $("osd-cancel").disabled = busy;
    $("osd-save").disabled = busy || conflict || Boolean(draft?.token && !state?.overlays.some(row => row.token === draft.token));
    for (const control of $("osd-list").querySelectorAll("button"))
      control.disabled = busy || (conflict && control.dataset.osdDelete === "true");
  }

  function confirmDiscard() {
    return !draft?.dirty || window.confirm("Discard unsaved OSD changes?");
  }

  function clearDraft() {
    draft = undefined;
    conflict = false;
    $("osd-conflict").hidden = true;
    $("osd-review").hidden = false;
    $("osd-saved-version").replaceChildren();
    form.hidden = true;
  }

  function renderSelection() {
    selectOptions(channel, channels.map(item => item.token), channelToken,
      token => {
        const name = channels.find(item => item.token === token).name;
        return channels.filter(item => item.name === name).length > 1 ? name + " (" + token + ")" : name;
      });
    channelToken = channel.value;
    const sources = channels.find(item => item.token === channelToken)?.sources ?? [];
    selectOptions(source, sources.map(item => item.token), sourceToken, token => {
      const item = sources.find(entry => entry.token === token);
      return item.name === token ? token : item.name + " (" + token + ")";
    });
    sourceToken = source.value;
    const profiles = sources.find(item => item.token === sourceToken)?.profiles ?? [];
    $("osd-profiles").textContent = profiles.length
      ? "Affected profiles: " + profiles.map(profile => profile.name).join(", ")
      : sourceToken ? "No active video profile uses this configuration." : "";
  }

  function typeOf(overlay) {
    return overlay.image ? "Image" : overlay.textType;
  }

  function renderList() {
    $("osd-workspace").hidden = !state;
    if (!state) return;
    const {overlays, options, usage} = state;
    const limits = options.limits;
    const types = [...options.textTypes, ...(limits.image ? ["Image"] : [])];
    $("osd-capacity").textContent = usage.total + " of " + limits.total + " overlays · " +
      types.map(type => display(type) + " " + (usage.types[type] ?? 0) +
        "/" + (type === "Image" ? limits.image : limits.text)).join(" · ");
    $("osd-images").hidden = Boolean(limits.image);
    $("osd-list").replaceChildren(...overlays.map(overlay => {
      const row = node("li");
      const content = overlay.image || overlay.text || [...(overlay.fields || []).map(display), ...(overlay.ports || []).map(portLabel)].join(", ");
      const label = display(typeOf(overlay)) + " · " + overlay.token + (content ? " · " + content : "");
      const edit = button("Edit", () => begin(overlay));
      const remove = button("Delete", () => deleteOverlay(overlay));
      remove.dataset.osdDelete = "true";
      edit.setAttribute("aria-label", "Edit overlay " + overlay.token);
      remove.setAttribute("aria-label", "Delete overlay " + overlay.token);
      row.append(node("span", label), edit, remove);
      return row;
    }));
    if (!overlays.length) $("osd-list").append(node("li", "No overlays"));
  }

  async function load(refreshCatalog = false) {
    if (busy) return;
    busy = true;
    updateButtons();
    try {
      if (refreshCatalog) channels = (await request()).channels;
      renderSelection();
      state = sourceToken ? await request(sourceToken) : undefined;
      notice(sourceToken ? "" : "No active video source configuration is available.");
    } catch (error) {
      state = undefined;
      notice(error.message, true);
    } finally {
      busy = false;
      renderList();
      updateButtons();
    }
  }

  function startSelection(event) {
    if (!confirmDiscard()) {
      channel.value = channelToken;
      source.value = sourceToken;
      return;
    }
    clearDraft();
    if (event.target === channel) {
      channelToken = channel.value;
      sourceToken = "";
    } else {
      sourceToken = source.value;
    }
    load();
  }

  function defaults(options) {
    const [dark, light] = options.rgb;
    return {
      position: options.positions[0], x: 0, y: 0, text: "", fields: [], ports: [],
      dateFormat: options.dateFormats[0], timeFormat: options.timeFormats[0],
      fontSize: Math.min(options.fontSizes[1], Math.max(options.fontSizes[0], 24)),
      family: options.families[0], image: options.images[0],
      foreground: {red: light, green: light, blue: light, transparency: 0},
      background: {red: dark, green: dark, blue: dark, transparency: 96}
    };
  }

  function begin(overlay) {
    if (!confirmDiscard()) return;
    clearDraft();
    const values = {...defaults(state.options), ...structuredClone(overlay ?? {})};
    draft = {token: overlay?.token, type: overlay ? typeOf(overlay) : state.options.textTypes[0], values, dirty: false};
    $("osd-editor-title").textContent = overlay ? "Edit " + overlay.token : "New overlay";
    form.hidden = false;
    renderForm();
    updateButtons();
    $("osd-type").focus();
  }

  function field(parent, label, input, id, update) {
    const wrapper = node("label", label);
    input.id = "osd-" + id;
    input.addEventListener(input.tagName === "SELECT" ? "change" : "input", () => {
      draft.dirty = true;
      update(input);
    });
    wrapper.append(input);
    parent.append(wrapper);
  }

  function choose(parent, label, id, options, value, update) {
    const select = node("select");
    selectOptions(select, options, value);
    field(parent, label, select, id, input => update(input.value));
  }

  function number(parent, label, id, pair, step, values, key) {
    const input = node("input");
    input.type = "number";
    [input.min, input.max] = pair;
    input.step = step;
    input.required = true;
    input.value = values[key];
    field(parent, label, input, id, element => { values[key] = element.value; });
  }

  function redraw(id) {
    renderForm();
    $(id)?.focus();
  }

  function portLabel(port) {
    return `${port.kind === "DigitalInput" ? "Digital Input" : "Relay Output"} ${port.token}`;
  }

  function orderedFields(parent, options, fields, port = false) {
    const group = node("fieldset");
    group.append(node("legend", port ? "Device I/O status" : "Dynamic fields"));
    const list = node("ol", undefined, "osd-fields");
    const chooseField = node("select");
    const id = port ? "osd-port-" : "osd-field-";
    const key = port ? value => `${value.kind}:${value.token}` : value => value;
    const label = port ? portLabel : display;
    const available = new Map(options.map(value => [key(value), value]));
    const selected = new Set(fields.map(key));
    chooseField.id = id + "choice";
    const choices = [...available.keys()].filter(value => !selected.has(value));
    selectOptions(chooseField, choices, undefined, value => label(available.get(value)));
    chooseField.setAttribute("aria-label", port ? "Device I/O port to add" : "Dynamic field to add");
    const add = button(port ? "Add port" : "Add field", () => {
      fields.push(available.get(chooseField.value));
      draft.dirty = true;
      redraw(chooseField.id);
    });
    add.disabled = !choices.length;
    chooseField.disabled = !choices.length;
    fields.forEach((value, index) => {
      const row = node("li");
      const field = key(value), nameId = id + field;
      const move = (offset, action) => {
        const target = index + offset;
        const control = button(action, () => {
          [fields[index], fields[target]] = [fields[target], fields[index]];
          draft.dirty = true;
          redraw(nameId);
        });
        control.disabled = target < 0 || target >= fields.length;
        control.setAttribute("aria-label", action + " " + label(value));
        return control;
      };
      const remove = button("Remove", () => {
        fields.splice(index, 1);
        draft.dirty = true;
        redraw(chooseField.id);
      });
      remove.setAttribute("aria-label", "Remove " + label(value));
      const name = node("span", label(value) + (available.has(field) ? "" : " (unavailable)"));
      name.id = nameId;
      name.tabIndex = -1;
      row.append(name, move(-1, "Move up"), move(1, "Move down"), remove);
      list.append(row);
    });
    const controls = node("div", undefined, "osd-field-actions");
    controls.append(chooseField, add);
    group.append(list, controls);
    parent.append(group);
  }

  function color(parent, title, id, options, values) {
    const group = node("fieldset", undefined, "recording-fields");
    group.append(node("legend", title));
    for (const key of ["red", "green", "blue"])
      number(group, key[0].toUpperCase() + key.slice(1), id + "-" + key, options.rgb, "any", values, key);
    number(group, "Transparency", id + "-transparency", options.transparency, 1, values, "transparency");
    parent.append(group);
  }

  function renderForm() {
    const {options} = state;
    const {values, type} = draft;
    const layout = node("div", undefined, "recording-fields");
    settings.replaceChildren(node("legend", "Overlay settings"), layout);
    choose(layout, "Type", "type", [...options.textTypes, ...(options.images.length ? ["Image"] : [])], type, value => {
      draft.type = value;
      redraw("osd-type");
    });
    choose(layout, "Position", "position", options.positions, values.position, value => {
      values.position = value;
      redraw("osd-position");
    });
    if (values.position === "Custom") {
      number(layout, "X (−1 left, 1 right)", "x", options.coordinates, "any", values, "x");
      number(layout, "Y (−1 bottom, 1 top)", "y", options.coordinates, "any", values, "y");
    }
    if (type === "Image") {
      choose(layout, "Installed image", "image", options.images, values.image, value => { values.image = value; });
      return;
    }
    choose(layout, "Font family", "family", options.families, values.family, value => { values.family = value; });
    number(layout, "Font size (px)", "font-size", options.fontSizes, 1, values, "fontSize");
    if (type === "Date" || type === "DateAndTime")
      choose(layout, "Date format (UTC)", "date-format", options.dateFormats, values.dateFormat, value => { values.dateFormat = value; });
    if (type === "Time" || type === "DateAndTime")
      choose(layout, "Time format (UTC)", "time-format", options.timeFormats, values.timeFormat, value => { values.timeFormat = value; });
    if (type === "Plain") {
      const text = node("textarea");
      text.rows = 2;
      text.maxLength = 1024;
      text.value = values.text;
      field(settings, "Plain text", text, "text", input => { values.text = input.value; });
      orderedFields(settings, options.fields, values.fields);
      orderedFields(settings, options.ports, values.ports, true);
    }
    color(settings, "Foreground", "foreground", options, values.foreground);
    color(settings, "Background", "background", options, values.background);
  }

  function readForm() {
    const {values, type} = draft;
    const {position, x, y, image, text, fields, ports, dateFormat, timeFormat, fontSize, family, foreground, background} = values;
    const overlay = {position};
    if (position === "Custom") Object.assign(overlay, {x: Number(x), y: Number(y)});
    if (type === "Image") return {...overlay, image};
    const numbers = color => Object.fromEntries(Object.entries(color).map(([field, value]) => [field, Number(value)]));
    Object.assign(overlay, {textType: type, fontSize: Number(fontSize), family,
      foreground: numbers(foreground), background: numbers(background)});
    if (type === "Plain") Object.assign(overlay, {text, fields, ports});
    if (type === "Date" || type === "DateAndTime") overlay.dateFormat = dateFormat;
    if (type === "Time" || type === "DateAndTime") overlay.timeFormat = timeFormat;
    return overlay;
  }

  async function mutate(command) {
    if (busy || conflict) return;
    busy = true;
    updateButtons();
    try {
      await request(null, {...command, source: sourceToken, revision: state.revision});
    } catch (error) {
      if (error.code === "conflict") {
        conflict = true;
        $("osd-conflict").hidden = false;
        $("osd-review").hidden = false;
      }
      notice(error.message, true);
      busy = false;
      updateButtons();
      return;
    }
    clearDraft();
    busy = false;
    await load();
    if (state) notice(command.action === "delete" ? "Overlay deleted." : "Overlay saved.");
  }

  function deleteOverlay(overlay) {
    if (!confirmDiscard() || !window.confirm("Delete overlay " + overlay.token + "?")) return;
    mutate({action: "delete", token: overlay.token});
  }

  $("osd-review").addEventListener("click", async () => {
    busy = true;
    updateButtons();
    try {
      state = await request(sourceToken);
      conflict = false;
      renderList();
      $("osd-review").hidden = true;
      const saved = state.overlays.find(row => row.token === draft?.token);
      if (saved) {
        const details = node("details");
        details.open = true;
        details.append(node("summary", "Current saved version of " + saved.token),
          node("pre", JSON.stringify(saved, null, 2)));
        $("osd-saved-version").replaceChildren(details);
      }
      notice(draft?.token && !saved ? "This overlay was deleted by another client. Copy any values you need before closing the draft." :
        "Current overlays loaded. Review any retained draft before saving.");
    } catch (error) {
      notice(error.message, true);
    } finally {
      busy = false;
      updateButtons();
    }
  });

  channel.addEventListener("change", startSelection);
  source.addEventListener("change", startSelection);
  $("osd-refresh").addEventListener("click", () => {
    if (!confirmDiscard()) return;
    clearDraft();
    load(true);
  });
  $("osd-add").addEventListener("click", () => begin());
  $("osd-cancel").addEventListener("click", () => {
    if (!confirmDiscard()) return;
    clearDraft();
    updateButtons();
  });
  form.addEventListener("submit", event => {
    event.preventDefault();
    mutate({action: draft.token ? "update" : "create", token: draft.token, overlay: readForm()});
  });
  window.addEventListener("beforeunload", event => {
    if (draft?.dirty) {
      event.preventDefault();
      event.returnValue = "";
    }
  });
  load(true);
})();
