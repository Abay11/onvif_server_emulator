"use strict";

(() => {
  const page = document.getElementById("ptz");
  if (!page) return;

  const select = id => document.getElementById(`ptz-${id}`);
  const channel = select("channel"), profile = select("profile"), view = select("view");
  const message = select("message"), editor = select("editor"), capture = select("capture");
  const command = select("command"), spots = select("spots"), freshness = select("freshness");
  const axes = ["pan", "tilt", "zoom"];
  const endpoint = "/admin/api/ptz";
  const presetEdits = new Map();
  let catalog = [], selected = {}, data, editorTour, dirty = false;
  let polling, timer, generation = 0, active = true, writing = false, loading = false;
  let renderedDefinitions = "";

  function element(tag, text = "") {
    const node = document.createElement(tag);
    node.textContent = text;
    return node;
  }

  function button(label, action) {
    const control = element("button", label);
    control.type = "button";
    control.className = "button secondary";
    control.addEventListener("click", action);
    return control;
  }

  function label(text, control) {
    const result = element("label", text);
    result.append(control);
    return result;
  }

  function options(control, choices, value, placeholder) {
    control.replaceChildren();
    if (placeholder) control.add(new Option(placeholder, ""));
    for (const [key, name] of choices) control.add(new Option(name || key, key));
    control.value = value || control.options[0]?.value || "";
  }

  function announce(text, failed = false) {
    message.hidden = !text;
    message.textContent = text;
    message.classList.toggle("error", failed);
  }

  async function request(url, options = {}) {
    const response = await window.adminFetch(url, options);
    const body = await response.json();
    if (!response.ok) {
      const error = new Error(body.error || `PTZ request failed (${response.status})`);
      error.code = body.code;
      throw error;
    }
    return body;
  }

  function unsaved() {
    return dirty || presetEdits.size > 0 || capture.elements.name.value !== "";
  }

  function allowDiscard() {
    return !unsaved() || window.confirm("Discard your unsaved PTZ edits?");
  }

  function stopPolling() {
    generation++;
    clearTimeout(timer);
    polling?.abort();
    polling = undefined;
  }

  function resetView() {
    data = undefined;
    renderedDefinitions = "";
    presetEdits.clear();
    capture.reset();
    closeEditor();
    select("presets").replaceChildren();
    select("tours").replaceChildren();
    select("motion").replaceChildren();
    select("accessories").replaceChildren();
    view.hidden = true;
  }

  function updateSelectors() {
    const channels = catalog.map(item => [item.token, item.name]);
    if (selected.channel && !channels.some(([token]) => token === selected.channel))
      channels.push([selected.channel, `${selected.channel} (unavailable)`]);
    options(channel, channels, selected.channel, "Select a channel");
    const profiles = catalog.find(item => item.token === selected.channel)?.profiles || [];
    const choices = profiles.map(item => [item.token, item.name]);
    if (selected.profile && !choices.some(([token]) => token === selected.profile))
      choices.push([selected.profile, `${selected.profile} (unavailable)`]);
    options(profile, choices, selected.profile, choices.length ? "Select a profile" : "No usable PTZ profile");
  }

  async function loadCatalog(chooseInitial = false, signal = AbortSignal.timeout(5000)) {
    const next = await request(endpoint, {signal});
    if (signal.aborted || !active) return;
    catalog = next.channels;
    if (chooseInitial && !selected.channel && catalog.length) {
      selected = {channel: catalog[0].token, profile: catalog[0].profiles[0]?.token};
    }
    updateSelectors();
  }

  async function refreshCatalog() {
    if (loading || writing) return;
    loading = true;
    select("refresh").disabled = true;
    try {
      await loadCatalog(true);
      if (!selected.profile) announce("Select a channel with an available PTZ profile.");
      else {
        announce("");
        restartPolling();
      }
    } catch (error) {
      announce(error.message, true);
    } finally {
      loading = false;
      select("refresh").disabled = false;
    }
  }

  function changeSelection(channelToken, profileToken) {
    if (!allowDiscard()) {
      updateSelectors();
      return;
    }
    stopPolling();
    resetView();
    selected = {channel: channelToken, profile: profileToken};
    updateSelectors();
    announce(profileToken ? "" : "Select an available PTZ profile for this channel.");
    if (profileToken) poll();
  }

  function restartPolling() {
    stopPolling();
    if (active && selected.profile && !writing) poll();
  }

  async function poll() {
    const current = generation;
    const controller = new AbortController();
    polling = controller;
    const timeout = setTimeout(() => controller.abort(), 4500);
    try {
      const result = await request(`${endpoint}?${new URLSearchParams(selected)}`, {signal: controller.signal});
      if (current !== generation || !active) return;
      if (!data) announce("");
      render(result);
    } catch (error) {
      if (current !== generation || !active) return;
      const problem = controller.signal.aborted ? "PTZ refresh timed out" : error.message;
      if (data) freshness.textContent = `Stale sample from ${data.status.utc}. ${problem}`;
      else announce(problem, true);
      if (error.code === "target") {
        try {
          await loadCatalog(false, controller.signal);
        } catch {
          // Keep the selected tokens visible while catalog refresh is unavailable.
        }
      }
    } finally {
      clearTimeout(timeout);
      if (current === generation && active) {
        polling = undefined;
        timer = setTimeout(poll, 500);
      }
    }
  }

  function render(result) {
    data = result;
    view.hidden = false;
    displayStatus(result);
    displayDefinitions(result);
  }

  function definitionRows(target, rows) {
    const values = rows.map(([name, value]) => {
      const pair = element("div");
      pair.append(element("dt", name), element("dd", value));
      return pair;
    });
    target.replaceChildren(...values);
  }

  function coordinates(values) {
    return axes.map(axis => Number(values[axis]).toFixed(3));
  }

  function displayStatus(result) {
    const {status} = result;
    freshness.textContent = `${result.name} · Sampled ${status.utc}`;
    const [pan, tilt, zoom] = coordinates(status.position);
    const tour = status.tour;
    const recall = status.recall;
    definitionRows(select("motion"), [
      ["Pan", pan], ["Tilt", tilt], ["Zoom", zoom],
      ["Pan / tilt", status.panTiltMoving === "true" ? "Moving" : "Idle"],
      ["Zoom motion", status.zoomMoving === "true" ? "Moving" : "Idle"],
      ["Latest preset recall", recall
        ? `${recall.name || recall.token} · ${recall.outcome === "Invoked" ? "Recalling" : recall.outcome} · ${recall.profile}`
        : "None"],
      ["Active tour", tour.token
        ? `${tour.phase} · ${result.tours.find(item => item.token === tour.token)?.name || tour.token} · Profile ${tour.profile} · Spot ${tour.spot}`
        : "Idle"]
    ]);
    definitionRows(select("accessories"), [
      ["Washing procedure", status.washing === "true" ? "Running" : "Idle"],
      ["Last accepted command", status.auxiliaryCommand || "None"],
      ...Object.entries(status.accessories || {})
    ]);
  }

  function displayDefinitions(result) {
    const definitions = JSON.stringify([result.presets, result.tours, result.commands, result.limits, result.home, result.speedLimits]);
    if (definitions === renderedDefinitions) return;
    renderedDefinitions = definitions;
    const presetRows = result.presets.map(preset => {
      const row = element("div");
      row.className = "ptz-fields ptz-row";
      const name = element("input");
      name.maxLength = 64;
      const draft = presetEdits.get(preset.token);
      name.value = draft?.name ?? preset.name;
      name.addEventListener("input", () => {
        if (name.value === preset.name && (!draft || draft.version === preset.version))
          presetEdits.delete(preset.token);
        else
          presetEdits.set(preset.token, {name: name.value, version: draft?.version ?? preset.version});
      });
      row.append(label("Preset name", name), element("span", coordinates(preset.position).join(" / ")),
        button("Capture update", () => {
          const edit = presetEdits.get(preset.token);
          send("update-preset", {token: preset.token, name: name.value, version: edit?.version ?? preset.version},
            "Preset updated.", () => presetEdits.delete(preset.token));
        }),
        button("Recall", () => send("recall-preset", {token: preset.token}, "Preset recall accepted.")),
        button("Remove", () => {
          if (window.confirm(`Remove preset ${preset.name || preset.token}?`))
            send("remove-preset", {token: preset.token, version: presetEdits.get(preset.token)?.version ?? preset.version},
              "Preset removed.", () => presetEdits.delete(preset.token));
        }));
      if (draft && draft.version !== preset.version)
        row.append(button("Reload saved preset", () => {
          if (!window.confirm("Discard this preset name edit?")) return;
          presetEdits.delete(preset.token);
          renderedDefinitions = "";
          displayDefinitions(data);
        }));
      return row;
    });
    for (const [token, draft] of presetEdits) {
      if (result.presets.some(item => item.token === token)) continue;
      const row = element("div", `Preset removed while editing ${draft.name || token}. `);
      row.append(button("Discard preset edit", () => {
        presetEdits.delete(token);
        renderedDefinitions = "";
        displayDefinitions(data);
      }));
      presetRows.push(row);
    }
    select("presets").replaceChildren(...(presetRows.length ? presetRows : [element("p", "No saved presets.")]));
    const tours = result.tours.map(tour => {
      const row = element("div");
      row.className = "ptz-fields ptz-row";
      row.append(element("strong", tour.name || tour.token),
        element("span", `${tour.spots.length} spots${tour.automatic === "true" ? " · Auto-start" : ""}`),
        button("Edit", () => openEditor(tour)));
      for (const operation of ["Start", "Pause", "Resume", "Stop"])
        row.append(button(operation, () => send("operate-tour", {token: tour.token, operation},
          `${operation} accepted.`)));
      row.append(button("Remove", () => {
        if (window.confirm(`Remove tour ${tour.name || tour.token}?`))
          send("remove-tour", {token: tour.token, version: tour.version}, "Tour removed.");
      }));
      return row;
    });
    select("tours").replaceChildren(...(tours.length ? tours : [element("p", "No saved tours for this profile.")]));
    const previous = command.value;
    options(command, result.commands.map(item => [item.command, item.command]), previous);
    if (!command.value && command.options.length) command.selectedIndex = 0;
    select("auxiliary").querySelector("button").disabled = !result.commands.length;
    select("new-tour").disabled = Number(result.maxTours) === 0;
    capture.querySelector("button").disabled = Number(result.maxPresets) === 0;
  }

  function markDirty() {
    dirty = true;
    select("draft-status").textContent = "Unsaved tour edits";
  }

  function closeEditor() {
    editor.hidden = true;
    editor.reset();
    editorTour = undefined;
    dirty = false;
    spots.replaceChildren();
  }

  function openEditor(tour) {
    if (dirty && !window.confirm("Discard the unsaved tour draft?")) return;
    closeEditor();
    editorTour = tour;
    editor.hidden = false;
    select("editor-title").textContent = tour ? `Edit ${tour.name || tour.token}` : "New tour";
    select("draft-status").textContent = "";
    for (const field of ["name", "backward", "repeats", "duration"])
      editor.elements[field].value = tour?.[field] ?? (field === "backward" ? "false" : "");
    editor.elements.automatic.checked = tour?.automatic === "true";
    for (const spot of tour?.spots || []) addSpot(spot);
    if (!tour) addSpot({});
    editor.elements.name.focus();
  }

  function numberInput(name, value, limits) {
    const input = element("input");
    input.type = "number";
    input.name = name;
    input.step = "any";
    input.min = limits.min;
    input.max = limits.max;
    input.value = value ?? "";
    return input;
  }

  function addSpot(spot) {
    const row = element("li");
    const fields = element("div");
    fields.className = "ptz-fields";
    const target = element("select");
    target.name = "target";
    const choices = [["preset", "Preset"], ["position", "Explicit position"]];
    if (data.home === "true" || spot.target === "home") choices.splice(1, 0, ["home", "Home"]);
    options(target, choices, spot.target ?? (data.presets.length ? "preset" : "position"));
    const preset = element("select");
    preset.name = "preset";
    const presets = data.presets.map(item => [item.token, item.name || item.token]);
    if (spot.preset && !presets.some(([token]) => token === spot.preset))
      presets.push([spot.preset, `${spot.preset} (unavailable)`]);
    options(preset, presets, spot.preset, "Select a preset");
    const presetLabel = label("Preset", preset);
    const positions = axes.map(axis => label(`Position ${axis}`,
      numberInput(`position-${axis}`, spot.position?.[axis], data.limits[axis])));
    const speeds = axes.map(axis => label(`Speed ${axis}`,
      numberInput(`speed-${axis}`, spot.speed?.[axis], data.speedLimits[axis])));
    function showTargetFields() {
      presetLabel.hidden = target.value !== "preset";
      for (const item of positions) {
        item.hidden = target.value !== "position";
        item.querySelector("input").disabled = item.hidden;
      }
    }
    target.addEventListener("change", showTargetFields);
    showTargetFields();
    fields.append(label("Target", target), presetLabel, ...positions, ...speeds,
      label("Dwell (seconds)", numberInput("stay", spot.stay, {min: 0, max: 3600})),
      button("Move up", () => {
        if (!row.previousElementSibling) return;
        spots.insertBefore(row, row.previousElementSibling);
        markDirty();
      }),
      button("Move down", () => {
        if (!row.nextElementSibling) return;
        spots.insertBefore(row.nextElementSibling, row);
        markDirty();
      }),
      button("Remove spot", () => {
        row.remove();
        markDirty();
      }));
    row.append(fields);
    spots.append(row);
  }

  function tourDraft() {
    const optional = input => input.value === "" ? undefined : input.valueAsNumber;
    const draft = {
      name: editor.elements.name.value,
      backward: editor.elements.backward.value === "true",
      automatic: editor.elements.automatic.checked,
      repeats: optional(editor.elements.repeats),
      duration: optional(editor.elements.duration),
      spots: Array.from(spots.children, row => {
        const input = name => row.querySelector(`[name="${name}"]`);
        const values = group => Object.fromEntries(axes.map(axis => [axis, optional(input(`${group}-${axis}`))]));
        const target = input("target").value;
        return {target, preset: target === "preset" ? input("preset").value : undefined,
          position: target === "position" ? values("position") : undefined,
          speed: values("speed"), stay: optional(input("stay"))};
      })
    };
    if (editorTour) Object.assign(draft, {token: editorTour.token, version: editorTour.version});
    return draft;
  }

  async function send(action, fields, accepted, onSuccess) {
    if (writing || !data || !active) return;
    writing = true;
    stopPolling();
    channel.disabled = profile.disabled = view.inert = true;
    announce("Submitting PTZ request…");
    try {
      const result = await request(endpoint, {method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "ptz"},
        body: JSON.stringify({...fields, ...selected, action}), signal: AbortSignal.timeout(6000)});
      onSuccess?.();
      if (active) render(result.view);
      announce(accepted);
    } catch (error) {
      announce(error.message, true);
    } finally {
      writing = false;
      channel.disabled = profile.disabled = view.inert = false;
      restartPolling();
    }
  }

  channel.addEventListener("change", () => {
    const token = channel.value;
    changeSelection(token, catalog.find(item => item.token === token)?.profiles[0]?.token);
  });
  profile.addEventListener("change", () => changeSelection(channel.value, profile.value));
  select("refresh").addEventListener("click", refreshCatalog);
  capture.addEventListener("submit", event => {
    event.preventDefault();
    send("capture-preset", {name: capture.elements.name.value}, "Preset captured.", () => capture.reset());
  });
  select("new-tour").addEventListener("click", () => openEditor());
  select("cancel-tour").addEventListener("click", () => {
    if (!dirty || window.confirm("Discard the unsaved tour draft?")) closeEditor();
  });
  select("add-spot").addEventListener("click", () => {
    if (spots.children.length >= 64) {
      announce("A tour can contain up to 64 spots.", true);
      return;
    }
    addSpot({});
    markDirty();
  });
  editor.addEventListener("input", markDirty);
  editor.addEventListener("submit", event => {
    event.preventDefault();
    send(editorTour ? "update-tour" : "create-tour", tourDraft(), "Tour saved.", closeEditor);
  });
  select("auxiliary").addEventListener("submit", event => {
    event.preventDefault();
    send("auxiliary", {command: command.value}, `Accepted ${command.value}.`);
  });

  window.addEventListener("beforeunload", event => {
    if (!unsaved()) return;
    event.preventDefault();
    event.returnValue = "";
  });
  window.addEventListener("pagehide", () => { active = false; stopPolling(); });
  window.addEventListener("pageshow", event => {
    if (event.persisted) {
      active = true;
      refreshCatalog();
    }
  });
  refreshCatalog();
})();
