"use strict";
(() => {
  const $ = (id) => document.getElementById(id);
  const view = document.querySelector("main > section").id;
  const truth = (value) => value === true || value === "true";
  const array = (value) => Array.isArray(value) ? value : [];
  const clone = (value) => structuredClone(value);
  const kinds = ["VideoSource", "VideoEncoder", "AudioSource", "AudioEncoder", "AudioOutput", "AudioDecoder", "Metadata", "Analytics", "PTZ", "Receiver"];
  const ownerByType = new Map();
  let state, media, channelDraft, dirty = false, busy = false;
  const label = (text) => text.replace(/([a-z])([A-Z])/g, "$1 $2");
  function node(tag, text, className) {
    const item = document.createElement(tag);
    if (text !== undefined) item.textContent = text;
    if (className) item.className = className;
    return item;
  }
  function button(text, action, kind = "secondary") {
    const item = node("button", text, `button ${kind}`);
    item.type = "button"; item.addEventListener("click", action); return item;
  }
  function message(text, failure = false) {
    const notice = $(`${view}-message`);
    notice.textContent = text;
    notice.className = `notice ${failure ? "error" : "success"}`;
    notice.hidden = !text;
  }
  function popup(summary, issues = []) {
    $("config-error-summary").textContent = summary;
    const target = $("config-error-details"); target.replaceChildren();
    for (const issue of issues) {
      const row = node("li");
      row.append(node("strong", `${issue.file || "Settings"} · ${issue.path || "/"}`), node("p", issue.message)); target.append(row);
    }
    target.hidden = !issues.length;
    if (!$("config-error-dialog").open) $("config-error-dialog").showModal();
  }
  function leave() {
    return !dirty || window.confirm(view === "channels" ? "Discard unsaved channel changes?" : "Discard unsaved configuration changes?");
  }
  function markDirty() {
    dirty = true;
    message("Unsaved changes. Save configuration to apply them.");
  }
  function mediaEntry() { return state.files.find((item) => item.name === "media_profiles.config"); }
  function restartNotice(required) {
    const notice = $(`${view}-restart`);
    notice.hidden = !required;
    notice.textContent = "Saved settings require an application restart. Open System to apply them.";
  }
  async function loadConfiguration() {
    const response = await window.adminFetch("/admin/api/configuration", {cache: "no-store", signal: AbortSignal.timeout(10000)});
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    return response.json();
  }
  async function load() {
    try {
      state = await loadConfiguration();
      if (view === "configuration") {
        media = JSON.parse(mediaEntry().document);
        ownerByType.clear();
        for (const channel of array(state.active_channels)) {
          for (const [type, tokens] of Object.entries(channel.configurations || {})) {
            if (!ownerByType.has(type)) ownerByType.set(type, new Map());
            for (const token of tokens) ownerByType.get(type).set(token, channel.token);
          }
        }
        catalog();
      }
      restartNotice(state.restart_required);
      return true;
    } catch (error) {
      message(`Configuration unavailable: ${error.message}`, true);
      return false;
    }
  }
  async function save(file, document, success, revision = state.files.find((item) => item.name === file).revision) {
    if (busy) return;
    busy = true; $(`${view}-workspace`).inert = true;
    try {
      const response = await window.adminFetch("/admin/api/configuration", {
        method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "configuration"},
        body: JSON.stringify({file, revision, document}), signal: AbortSignal.timeout(20000)
      });
      const result = await response.json();
      if (!response.ok) { popup(result.message || result.error, result.validation_errors || []); message(result.message || result.error, true); return; }
      dirty = false;
      if (await load()) {
        if (success) success(); else $(`${view}-editor`).replaceChildren(node("p", "Saved. Select an item to continue editing."));
        message(result.restart_required ? "Configuration saved. Changes take full effect only after restarting the application." : "Configuration saved and applied. Existing RTSP sessions retain their previous settings; reconnect to use the updated profile or metadata.");
        if (result.restart_required) $("configuration-saved-dialog").showModal();
      }
    } catch (error) { popup(`Save could not be confirmed: ${error.message}. Reload to inspect the current file before retrying.`); }
    finally { busy = false; $(`${view}-workspace`).inert = false; }
  }
  function channelOwner(type, entry) { return ownerByType.get(type)?.get(entry.token) || ""; }
  function channelName(token) { return array(state.active_channels).find((entry) => entry.token === token)?.name; }
  function catalogTitle(type) {
    if (type === "VideoEncoder") return "Video encoder (Media2)";
    if (type === "VideoEncoderConfigurations") return "Video encoder (Media)";
    return label(type);
  }
  function catalog() {
    const target = $("configuration-catalog");
    const firstRender = !target.querySelector("details");
    const opened = new Set([...target.querySelectorAll("details[open]")].map((group) => group.dataset.group));
    function details(title, key, initiallyOpen = false) {
      const group = node("details");
      group.dataset.group = key; group.open = opened.has(key) || (firstRender && initiallyOpen);
      group.append(node("summary", title));
      return group;
    }
    target.replaceChildren();
    const channels = array(state.active_channels);
    const profiles = array(media.MediaProfiles);
    const catalogs = Object.entries(media).filter(([type]) => type !== "MediaProfiles" && type !== "AudioOutputs")
      .map(([type, entries]) => [type, array(entries).filter((entry) => entry.token)])
      .filter(([, entries]) => entries.length);
    const unassigned = {token: "", name: channels.length ? "Unassigned profiles" : "Media configuration"};
    for (const [index, channel] of [...channels, unassigned].entries()) {
      const groupProfiles = profiles.filter((profile) => (profile.channel || "") === channel.token);
      const groupCatalogs = catalogs.map(([type, entries]) => [type, entries.filter((entry) => channelOwner(type, entry) === channel.token)]);
      if (!channel.token && !groupProfiles.length && !groupCatalogs.some(([, entries]) => entries.length)) continue;
      const group = details(channel.name, `channel:${channel.token}`, index === 0);
      group.className = "channel-catalog";
      group.append(node("h3", "Media profiles"));
      for (const profile of groupProfiles) group.append(button(`${profile.Name}${truth(profile.fixed) ? " · fixed" : ""}`, () => { if (leave()) editProfile(profile); }));
      if (groupCatalogs.some(([, entries]) => entries.length)) group.append(node("h3", "ONVIF configurations"));
      for (const [type, entries] of groupCatalogs) {
        if (!entries.length) continue;
        const subGroup = details(catalogTitle(type), `${channel.token}:${type}`);
        for (const entry of entries) subGroup.append(button(entry.Name || entry.token, () => { if (leave()) editEntity(type, entry); }));
        group.append(subGroup);
      }
      target.append(group);
    }
    target.append(button("Create media profile", () => { if (leave()) editProfile(null); }));
    const files = details("Configuration files · advanced", "files");
    for (const entry of state.files.filter((item) => item.name !== "users.config")) files.append(button(entry.name, () => { if (leave()) editFile(entry); }));
    target.append(files);
  }
  function form(title, note) {
    if (view === "configuration") $("configuration-selected").textContent = title;
    const editor = node("form", undefined, "detector-form configuration-form");
    editor.append(node("p", note, "table-note"));
    editor.addEventListener("invalid", (event) => { event.preventDefault(); popup(event.target.validationMessage); }, true);
    $(`${view}-editor`).replaceChildren(editor);
    return editor;
  }
  function input(parent, key, value, readOnly = false, changed = markDirty) {
    if (value && typeof value === "object" && !Array.isArray(value)) {
      const box = node("fieldset"); box.append(node("legend", label(key)));
      for (const [name, child] of Object.entries(value)) box.append(input(value, name, child, readOnly, changed));
      return box;
    }
    const wrapper = node("label", `${label(key)}${readOnly ? " (read-only)" : ""}`);
    let control;
    if (Array.isArray(value) || (value === "" && ["rules", "analyticsModules", "compatibleModuleAnalytics", "AnalyticsModules"].includes(key))) {
      control = node("textarea"); control.rows = 4; control.value = JSON.stringify(value === "" ? [] : value, null, 2);
      control.addEventListener("input", () => {
        try { const parsed = JSON.parse(control.value); if (!Array.isArray(parsed)) throw new Error(); parent[key] = parsed; control.setCustomValidity(""); }
        catch { control.setCustomValidity("Enter a valid JSON array"); }
        changed();
      });
    } else {
      control = node("input");
      control.type = (typeof value === "boolean" || ["true", "false"].includes(value)) ? "checkbox" : key === "password" ? "password" : "text";
      if (control.type === "checkbox") control.checked = truth(value); else control.value = value ?? "";
      const update = () => { parent[key] = control.type === "checkbox" ? control.checked : control.value; changed(); };
      control.addEventListener("input", update);
      control.addEventListener("change", update);
    }
    control.dataset.configurationKey = key;
    control.readOnly = readOnly; if (control.type === "checkbox") control.disabled = readOnly;
    wrapper.append(control); return wrapper;
  }
  function actions(editor, onSubmit, onCancel = () => {
    dirty = false; $("configuration-editor").replaceChildren(node("p", "Select a profile, configuration or file."));
  }) {
    const row = node("div", undefined, "dialog-actions");
    const submit = node("button", "Save configuration", "button secondary"); submit.type = "submit";
    row.append(submit, button("Cancel edits", onCancel));
    editor.append(row);
    editor.addEventListener("submit", (event) => { event.preventDefault(); onSubmit(); });
    return row;
  }
  function compatible(type, candidate, profile) {
    if (state.active_channels.length) {
      const attachedType = kinds.find((key) => profile[key]);
      const owner = profile.channel || (attachedType && channelOwner(attachedType, {token: profile[attachedType]}));
      if (owner && channelOwner(type, candidate) !== owner) return false;
    }
    const source = array(media.VideoSource).find((item) => item.token === profile.VideoSource);
    if (type === "Metadata" && !state.metadata_enabled) return false;
    if (type === "Analytics" && source) return array(source.CompatibleAnalyticsConfigurations).includes(candidate.token);
    if (type === "PTZ" && source) return array(source.CompatiblePtzNodes).includes(candidate.NodeToken);
    return true;
  }
  function newToken(prefix) {
    const bytes = crypto.getRandomValues(new Uint8Array(12));
    return prefix + "_" + Array.from(bytes, (value) => value.toString(16).padStart(2, "0")).join("");
  }
  const channelCode = (index) => `CH${String(index + 1).padStart(2, "0")}`;
  function channelLabel(index, name) {
    return Array.from(`${channelCode(index)} - ${name.replace(/^CH\d+ - /, "")}`).slice(0, 64).join("");
  }
  function templateName(type, item, index) {
    const name = item.Name;
    if (type === "MediaProfiles" && /^MainProfile$/i.test(name)) return "Main stream";
    if (type === "MediaProfiles" && /^SecondProfile$/i.test(name)) return "Secondary stream";
    if (type === "VideoSource" && name === item.token) return "Video source";
    if (["VideoEncoder", "VideoEncoderConfigurations"].includes(type) && /^VideoEncConfig\d+$/.test(name))
      return `Video encoder ${index + 1}`;
    return name;
  }
  function copyChannel(template, index) {
    const channel = clone(template);
    const code = channelCode(index);
    const media = channel.media;
    const replacements = new Map();
    function assign(type, old, prefix) {
      if (!replacements.has(type)) replacements.set(type, new Map());
      const tokens = replacements.get(type);
      if (!tokens.has(old)) tokens.set(old, newToken(`${prefix}_${code}_${tokens.size + 1}`));
      return tokens.get(old);
    }
    const video = assign("VideoSources", channel.videoSource.token, "VideoSource");
    for (const [type, entries] of Object.entries(media)) {
      const primary = type === "VideoEncoderConfigurations" ? "VideoEncoder" : type === "PTZConfigurationOptions" ? "PTZ" : type;
      const field = type === "AudioSources" ? "Token" : "token";
      const prefix = type === "AudioSources" ? "AudioSource" : type === "MediaProfiles" ? "Profile" : `${primary}Config`;
      for (const [position, item] of array(entries).entries()) {
        if (item.Name) item.Name = channelLabel(index, templateName(type, item, position));
        if (item[field]) item[field] = assign(primary, item[field], prefix);
        if (type === "PTZ") item.NodeToken = assign("PTZNodes", item.NodeToken, "PTZNode");
      }
    }
    const token = (type, value) => replacements.get(type)?.get(value) || value;
    channel.token = newToken(`Channel_${code}`);
    channel.name = `Channel ${index + 1}`;
    channel.videoSource.token = video;
    for (const profile of media.MediaProfiles) {
      delete profile.channel;
      for (const type of kinds) if (profile[type]) profile[type] = token(type, profile[type]);
    }
    for (const source of media.VideoSource) {
      source.SourceToken = video;
      for (const [field, type] of [["CompatiblePtzNodes", "PTZNodes"], ["CompatibleAnalyticsConfigurations", "Analytics"]])
        if (Array.isArray(source[field])) source[field] = source[field].map((item) => token(type, item));
    }
    for (const source of array(media.AudioSource)) source.SourceToken = token("AudioSources", source.SourceToken);
    for (const output of array(media.AudioOutput)) output.OutputToken = newToken(`AudioOutput_${code}`);
    return channel;
  }
  const audioBackchannelTypes = ["AudioOutput", "AudioDecoder"];
  function addAudioBackchannelCatalogs(channel, defaults) {
    const catalog = channel.media;
    for (const type of audioBackchannelTypes) {
      if (array(catalog[type]).length) continue;
      const config = defaults?.[type] || (type === "AudioOutput" ? {
        token: newToken("AudioOutputConfig"), Name: "Audio output", OutputToken: newToken("AudioOutput"), OutputLevel: 100
      } : {token: newToken("AudioDecoderConfig"), Name: "Audio decoder"});
      catalog[type] = [clone(config)];
    }
  }
  function choiceControl(title, value, options, update) {
    const wrap = node("label", title), select = node("select");
    for (const [key, text] of options) {
      const option = node("option", text); option.value = key; select.append(option);
    }
    select.value = value;
    select.addEventListener("change", () => update(select.value));
    wrap.append(select);
    return wrap;
  }
  function initLiveAudio() {
    const target = $("live-audio-profiles");
    const drafts = new Map();
    let active, saving = false;
    function status(text, failure = false) {
      const notice = $("live-audio-message");
      notice.hidden = !text;
      notice.textContent = text;
      notice.className = `notice ${failure ? "error" : "success"}`;
    }

    function rebaseTopology(saved) {
      const entry = state?.files.find((item) => item.name === "channels.config");
      if (!entry || entry.revision !== saved.previous_revision) return;
      const before = JSON.parse(entry.document).channels;
      const after = JSON.parse(saved.document).channels;
      const fields = {
        AudioEncoder: ["Name", "Bitrate", "SampleRate", "Encoding", "WireVariant"],
        AudioSource: ["Name", "SourceToken"],
        MediaProfiles: ["AudioSource", "AudioEncoder"]
      };
      for (const draft of array(channelDraft?.channels)) {
        const previous = before.find((channel) => channel.token === draft.token);
        const current = after.find((channel) => channel.token === draft.token);
        if (!previous || !current || !array(draft.media.AudioSources).length) continue;
        for (const [type, keys] of Object.entries(fields)) {
          const oldItems = new Map(array(previous.media[type]).map((item) => [item.token, item]));
          const draftItems = new Map(array(draft.media[type]).map((item) => [item.token, item]));
          const activeItems = new Map(array(current.media[type]).map((item) => [item.token, item]));
          for (const [token, item] of activeItems) {
            const old = oldItems.get(token);
            const pending = draftItems.get(token);
            if (!old && !pending && type !== "MediaProfiles") {
              draft.media[type].push(clone(item));
            } else if (pending && old) {
              for (const key of keys) {
                if (String(pending[key]) !== String(old[key])) continue;
                if (item[key] === undefined) delete pending[key];
                else pending[key] = item[key];
              }
            }
          }
        }
      }
      entry.document = saved.document;
      entry.revision = saved.revision;
    }
    async function apply(profile, encoder, bitrate) {
      if (saving || busy) return;
      saving = true;
      $("live-audio").inert = true;
      $("channels-workspace").inert = true;
      try {
        const command = {revision: active.revision, profile: profile.token, encoder: encoder.token};
        if (bitrate !== String(encoder.bitrate)) command.bitrate = Number(bitrate);
        const response = await window.adminFetch("/admin/api/live-audio", {
          method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "live-audio"},
          body: JSON.stringify(command), signal: AbortSignal.timeout(20000)
        });
        const result = await response.json();
        if (!response.ok) {
          status(result.message || result.error, true);
          return;
        }
        rebaseTopology(result.topology);
        active = result.audio;
        drafts.delete(profile.token);
        render();
        status("Live audio saved. Reconnect affected streams to use the current audio settings.");
      } catch (error) {
        status(`Save could not be confirmed: ${error.message}`, true);
      } finally {
        saving = false;
        $("live-audio").inert = false;
        $("channels-workspace").inert = false;
      }
    }
    function render() {
      target.replaceChildren();
      for (const profile of array(active.profiles)) {
        const choices = array(active.encoders).filter((encoder) => encoder.channel === profile.channel);
        if (!choices.length) continue;
        const row = node("fieldset");
        row.append(node("legend", profile.name));
        const encoderLabel = node("label", "Audio encoder");
        const bitrateLabel = node("label", "Bitrate (kbps)");
        const encoderSelect = node("select");
        const bitrateSelect = node("select");
        const affected = node("p", "", "table-note");
        const addOption = (select, value, text) => {
          const option = node("option", text);
          option.value = value;
          select.append(option);
        };
        if (!profile.encoder) addOption(encoderSelect, "", "Select an encoder");
        for (const encoder of choices)
          addOption(encoderSelect, encoder.token, encoder.name === encoder.variant ? encoder.name : `${encoder.name} · ${encoder.variant}`);
        encoderSelect.value = drafts.get(profile.token)?.encoder || profile.encoder;
        const selected = () => choices.find((encoder) => encoder.token === encoderSelect.value);
        const save = button("Save live audio", () => apply(profile, selected(), bitrateSelect.value), "primary");
        function describe() {
          const encoder = selected();
          save.disabled = !encoder || (encoder.token === profile.encoder && bitrateSelect.value === String(encoder.bitrate));
          const others = encoder && bitrateSelect.value !== String(encoder.bitrate)
            ? array(encoder.profiles).filter((item) => item.token !== profile.token)
            : [];
          affected.textContent = others.length ? `This bitrate change also affects ${others.map((item) => item.name).join(", ")}.` : "";
          affected.hidden = !others.length;
        }
        function rates(preferred) {
          bitrateSelect.replaceChildren();
          const encoder = selected();
          for (const bitrate of array(encoder?.BitrateList)) addOption(bitrateSelect, bitrate, bitrate);
          bitrateSelect.value = array(encoder?.BitrateList).includes(preferred) ? preferred : String(encoder?.bitrate ?? "");
          bitrateSelect.disabled = !encoder || bitrateSelect.options.length < 2;
          describe();
        }
        function remember() {
          drafts.set(profile.token, {encoder: encoderSelect.value, bitrate: bitrateSelect.value});
        }
        encoderSelect.addEventListener("change", () => { rates(); remember(); });
        bitrateSelect.addEventListener("change", () => { describe(); remember(); });
        rates(drafts.get(profile.token)?.bitrate);
        encoderLabel.append(encoderSelect);
        bitrateLabel.append(bitrateSelect);
        row.append(encoderLabel, bitrateLabel, affected, save);
        target.append(row);
      }
      if (!target.childElementCount) target.append(node("p", "No live profiles have an audio input."));
    }
    async function refresh() {
      if (saving) return;
      try {
        const response = await window.adminFetch("/admin/api/live-audio", {cache: "no-store", signal: AbortSignal.timeout(10000)});
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        active = await response.json();
        render();
        status("");
      } catch (error) {
        status(`Live audio unavailable: ${error.message}`, true);
      }
    }
    $("live-audio-refresh").addEventListener("click", refresh);
    refresh();
  }

  function editChannels() {
    dirty = false;
    const changed = markDirty;
    const entry = state.files.find((item) => item.name === "channels.config");
    const document = JSON.parse(entry.document);
    channelDraft = document;
    const editor = form("Saved topology", "You can use an existing channel as a template when increasing the channel count.");
    const active = array(state.active_channels);
    editor.append(node("p", `Active channels (${active.length}): ${active.map((channel) => channel.name).join(", ")}`, "table-note"));
    const controls = node("fieldset"); controls.append(node("legend", "Saved topology"));
    const resizeLabel = node("label", "Channel count"); const count = node("input");
    count.type = "number"; count.required = true; count.min = 1; count.max = 32; count.step = 1; count.value = document.channels.length;
    resizeLabel.append(count);
    const templateLabel = node("label", "Template for new channels"), templates = node("select");
    templateLabel.append(templates); controls.append(resizeLabel, templateLabel);
    const list = node("div", undefined, "channel-editor-list");
    const disabledComponents = new Map();
    function render() {
      const selectedTemplate = templates.value;
      templates.replaceChildren(...document.channels.map((channel, index) => {
        const choice = node("option", channel.name); choice.value = index; return choice;
      }));
      if (selectedTemplate && Number(selectedTemplate) < document.channels.length) templates.value = selectedTemplate;
      const openSingleChannel = list.childElementCount === 0 && document.channels.length === 1;
      const opened = new Set([...list.querySelectorAll("details[open]")].map((item) => item.dataset.channel));
      list.replaceChildren();
      for (const [index, channel] of document.channels.entries()) {
        const section = node("details");
        section.dataset.channel = channel.token; section.open = openSingleChannel || opened.has(channel.token);
        const title = node("summary", channel.name);
        const nameInput = input(channel, "name", channel.name, false, () => {
          title.textContent = channel.name;
          templates.options[index].textContent = channel.name;
          changed();
        });
        nameInput.querySelector("input").required = true;
        section.append(title, nameInput);
        const video = node("fieldset"); video.append(node("legend", "Video input"));
        const videoSource = channel.videoSource;
        const videoMode = videoSource.input?.mode || "inherit";
        video.append(choiceControl("Source", videoMode,
          [["inherit", "Use device setting"], ["synthetic", "Synthetic"], ["file", "JPEG file or sequence"]], (value) => {
            if (value === "inherit") delete videoSource.input;
            else videoSource.input = value === "file" ? {mode: value, path: ""} : {mode: value};
            changed(); render();
          }));
        if (videoMode === "file") {
          const field = input(videoSource.input, "path", videoSource.input.path, false, changed);
          const path = field.querySelector("input"); path.required = true; path.pattern = "/.+";
          video.append(field);
        }
        section.append(video);
        const catalog = channel.media;
        const audio = node("fieldset"); audio.append(node("legend", "Audio Output"));
        const routing = channel.audioOutput;
        const mode = routing.mode;
        const defaults = array(entry.audio_output_defaults).find((item) => item.channel === channel.token);
        audio.append(choiceControl("Destination", mode, [["disabled", "Disabled"], ["speaker", "Default speaker"], ["file", "File"]], (value) => {
          if (value === "disabled") {
            for (const type of audioBackchannelTypes) {
              delete catalog[type];
              for (const profile of catalog.MediaProfiles) delete profile[type];
            }
          } else {
            addAudioBackchannelCatalogs(channel, defaults);
          }
          channel.audioOutput = value === "file" ? {mode: value, format: routing.format || "wav", directory: routing.directory || ""} : {mode: value};
          changed(); render();
        }));
        if (mode === "file") {
          audio.append(choiceControl("Capture format", routing.format, [["wav", "WAV"], ["raw", "Raw PCM"], ["mp3", "MP3"]], (value) => {
            routing.format = value; changed();
          }));
          const directory = input(routing, "directory", routing.directory, false, changed);
          const path = directory.querySelector("input"); path.required = true; path.pattern = "/.*";
          audio.append(directory);
        }
        if (mode !== "disabled") {
          for (const profile of catalog.MediaProfiles) {
            if (!(profile.VideoSource && profile.VideoEncoder) && !(profile.AudioSource && profile.AudioEncoder)) continue;
            const attached = node("label", profile.Name), check = node("input");
            check.type = "checkbox"; check.checked = audioBackchannelTypes.every((type) => profile[type]);
            check.indeterminate = !check.checked && audioBackchannelTypes.some((type) => profile[type]);
            check.addEventListener("change", () => {
              for (const type of audioBackchannelTypes) {
                if (check.checked) profile[type] = catalog[type][0].token;
                else delete profile[type];
              }
              changed();
            });
            attached.prepend(check); audio.append(attached);
          }
        }
        section.append(audio);
        const components = [
          ["Audio", ["AudioSources", "AudioSource", "AudioEncoder"], ["AudioSource", "AudioEncoder"]],
          ["PTZ", ["PTZ", "PTZConfigurationOptions"], ["PTZ"]],
          ["Analytics", ["Analytics"], ["Analytics"]],
          ["Metadata", ["Metadata"], ["Metadata"]]
        ];
        for (const [label, catalogs, fields] of components) {
          const component = node("label", label); const enabled = node("input");
          enabled.type = "checkbox"; enabled.checked = array(catalog[catalogs[0]]).length > 0;
          enabled.disabled = label === "Metadata" && !state.metadata_enabled;
          const allow = label === "PTZ" ? "CompatiblePtzNodes" : label === "Analytics" ? "CompatibleAnalyticsConfigurations" : "";
          enabled.addEventListener("change", () => {
            const key = `${channel.token}:${label}`;
            if (!enabled.checked)
              disabledComponents.set(key, Object.fromEntries(catalogs.map((type) => [type, catalog[type]])));
            const saved = disabledComponents.get(key) || {};
            const needsTemplate = enabled.checked && !array(saved[catalogs[0]]).length;
            const defaults = needsTemplate ? copyChannel(JSON.parse(entry.document).channels[0], index).media : {};
            for (const type of catalogs) catalog[type] = enabled.checked ? saved[type] || defaults[type] || [] : [];
            if (allow) {
              const tokens = array(catalog[label]).map((item) => label === "PTZ" ? item.NodeToken : item.token);
              for (const source of catalog.VideoSource) source[allow] = [...new Set(tokens)];
            }
            if (!enabled.checked) for (const profile of catalog.MediaProfiles) for (const field of fields) delete profile[field];
            if (enabled.checked && !catalog[catalogs[0]].length) { enabled.checked = false; popup(`Choose a template that defines ${label}.`); }
            changed(); render();
          });
          component.prepend(enabled); section.append(component);
        }
        for (const profile of catalog.MediaProfiles) {
          const stream = node("fieldset"); stream.append(node("legend", profile.Name), input(profile, "Name", profile.Name, false, changed));
          const encoder = catalog.VideoEncoder.find((item) => item.token === profile.VideoEncoder);
          const legacy = catalog.VideoEncoderConfigurations.find((item) => item.token === profile.VideoEncoder);
          if (encoder && legacy) {
            const fields = [
              ["Width", "Width", encoder.Resolution, legacy.Resolution, 8, 2040, 8],
              ["Height", "Height", encoder.Resolution, legacy.Resolution, 8, 2040, 8],
              ["Frame rate", "FrameRateLimit", encoder.RateControl, legacy.RateControl, 1, 120, 1],
              ["JPEG quality", "Quality", encoder, legacy, 0, 10, "any"]
            ];
            for (const [label, name, current, other, min, max, step] of fields) {
              const wrap = node("label", label), number = node("input");
              number.type = "number"; number.min = min; number.max = max; number.step = step;
              number.required = true; number.value = current[name];
              number.addEventListener("input", () => { current[name] = other[name] = number.value; changed(); });
              wrap.append(number); stream.append(wrap);
            }
          }
          for (const type of ["AudioSource", "AudioEncoder", "Metadata", "Analytics", "PTZ"]) {
            if (!array(catalog[type]).length) continue;
            const wrap = node("label", label(type)), select = node("select");
            for (const item of [{token: "", Name: "Not attached"}, ...catalog[type]]) {
              const choice = node("option", item.Name || item.token); choice.value = item.token; select.append(choice);
            }
            select.value = profile[type] || "";
            select.addEventListener("change", () => { profile[type] = select.value; changed(); });
            wrap.append(select); stream.append(wrap);
          }
          if (catalog.MediaProfiles.length > 1) stream.append(button("Remove stream", () => {
            catalog.MediaProfiles = catalog.MediaProfiles.filter((item) => item !== profile); changed(); render();
          }, "danger"));
          section.append(stream);
        }
        section.append(button("Add stream", () => {
          const base = catalog.MediaProfiles.find((profile) => profile.VideoEncoder && profile.VideoSource);
          if (!base) { popup("Attach a video source and encoder to a template stream."); return; }
          const code = channelCode(index);
          const token = newToken(`VideoEncoderConfig_${code}`);
          let number = catalog.MediaProfiles.length + 1;
          while (catalog.MediaProfiles.some((item) => item.Name === channelLabel(index, `Stream ${number}`)) ||
                 catalog.VideoEncoder.some((item) => item.Name === channelLabel(index, `Video encoder ${number}`))) ++number;
          for (const type of ["VideoEncoder", "VideoEncoderConfigurations"]) {
            catalog[type].push({...clone(catalog[type].find((item) => item.token === base.VideoEncoder)), token, Name: channelLabel(index, `Video encoder ${number}`)});
          }
          catalog.MediaProfiles.push({...clone(base), token: newToken(`Profile_${code}`), VideoEncoder: token, Name: channelLabel(index, `Stream ${number}`)});
          changed(); render();
        }));
        list.append(section);
      }
    }
    controls.append(button("Apply channel count", () => {
      if (!count.reportValidity()) return;
      const size = Number(count.value);
      const removed = document.channels.slice(size);
      if (removed.length) {
        const profiles = removed.flatMap((channel) => channel.media.MediaProfiles.map((profile) => profile.Name));
        if (!window.confirm(`Remove channels and their profiles after restart? ${profiles.join(", ")}`)) return;
      }
      const template = document.channels[Number(templates.value)];
      document.channels.length = Math.min(size, document.channels.length);
      while (document.channels.length < size) document.channels.push(copyChannel(template, document.channels.length));
      changed(); render();
    }));
    render(); editor.append(controls, list);
    actions(editor, () => save("channels.config", JSON.stringify(document), editChannels, entry.revision),
      () => { editChannels(); message(""); });
  }
  function editProfile(original) {
    dirty = !original;
    const profile = original ? clone(original) : {token: `WebProfile_${Date.now()}_${Math.random().toString(36).slice(2, 8)}`, Name: "New profile", fixed: false};
    const editor = form(original ? `Media profile · ${profile.Name}` : "Create media profile", "Select a configuration to attach it. Choose Not attached to remove an association. Profiles and metadata apply to new connections without an application restart.");
    if (profile.channel) editor.append(node("p", channelName(profile.channel) || profile.channel, "table-note"));
    editor.append(input(profile, "Name", profile.Name), node("p", `Token: ${profile.token}`, "mono table-note"));
    const bindings = node("div", undefined, "configuration-bindings");
    function renderBindings() {
      bindings.replaceChildren();
      for (const type of kinds) {
        const candidates = array(media[type]); if (!candidates.length && !profile[type]) continue;
        const wrapper = node("label", label(type)); const select = node("select"); select.dataset.configurationType = type;
        const empty = node("option", "Not attached"); empty.value = ""; select.append(empty);
        const groups = new Map();
        for (const candidate of candidates) {
          const option = node("option", `${candidate.Name || candidate.token} · ${candidate.token}`);
          option.value = candidate.token; option.disabled = !compatible(type, candidate, profile);
          const owner = channelOwner(type, candidate);
          if (!owner) { select.append(option); continue; }
          if (!groups.has(owner)) {
            const group = node("optgroup");
            group.label = channelName(owner) || owner;
            groups.set(owner, group); select.append(group);
          }
          groups.get(owner).append(option);
        }
        select.value = profile[type] || "";
        select.addEventListener("change", () => {
          profile[type] = select.value; markDirty();
          if (state.active_channels.length || type === "VideoSource") {
            renderBindings();
            bindings.querySelector(`[data-configuration-type="${type}"]`)?.focus();
          }
        });
        wrapper.append(select); bindings.append(wrapper);
      }
    }
    renderBindings(); editor.append(bindings);
    const row = actions(editor, () => {
      if (!profile.Name.trim()) { popup("Profile name is required"); return; }
      const next = clone(media);
      if (original) next.MediaProfiles = array(next.MediaProfiles).map((item) => item.token === original.token ? profile : item);
      else next.MediaProfiles = [...array(next.MediaProfiles), profile];
      save("media_profiles.config", JSON.stringify(next), () => editProfile(media.MediaProfiles.find((item) => item.token === profile.token)));
    });
    if (original) {
      const remove = button("Delete profile", () => {
        if (!window.confirm(`Delete profile “${original.Name}”?`)) return;
        const next = clone(media); next.MediaProfiles = next.MediaProfiles.filter((item) => item.token !== original.token);
        save("media_profiles.config", JSON.stringify(next));
      }, "danger");
      remove.disabled = truth(original.fixed); remove.title = remove.disabled ? "Fixed profiles cannot be deleted" : ""; row.append(remove);
    }
  }
  function editEntity(type, original) {
    dirty = false;
    const value = clone(original);
    const editor = form(`${catalogTitle(type)} · ${original.Name || original.token}`, type === "Metadata" ? "Metadata changes apply to new RTSP connections. Filters and namespace bindings are validated before saving." : "Saved settings require an application restart to take full effect. Some emulator stream parameters are fixed and only change the advertised configuration.");
    const owner = channelOwner(type, original);
    if (owner) editor.append(node("p", channelName(owner) || owner, "table-note"));
    for (const [key, child] of Object.entries(value)) editor.append(input(value, key, child, ["token", "UseCount"].includes(key) || (type === "Analytics" && key === "rules")));
    if (type === "Analytics") editor.append(node("p", "Edit rule geometry and rule parameters in Detectors.", "table-note"));
    if (type === "Metadata") {
      for (const key of ["Analytics", "Filters", "AnalyticsModules"]) if (!(key in value)) editor.append(button(`Add ${label(key)}`, (event) => {
        event.currentTarget.disabled = true;
        value[key] = key === "Analytics" ? false : [];
        editor.insertBefore(input(value, key, value[key]), editor.lastElementChild); markDirty();
      }));
    }
    actions(editor, () => {
      const next = clone(media); next[type] = next[type].map((item) => item.token === original.token ? value : item);
      if (owner && value.Name !== original.Name && ["VideoEncoder", "VideoEncoderConfigurations"].includes(type)) {
        const pairedType = type === "VideoEncoder" ? "VideoEncoderConfigurations" : "VideoEncoder";
        const paired = next[pairedType].find((item) => item.token === value.token);
        if (paired) paired.Name = value.Name;
      }
      save("media_profiles.config", JSON.stringify(next), () => editEntity(type, media[type].find((item) => item.token === original.token)));
    });
  }
  function editFile(entry) {
    dirty = false;
    const editor = form(entry.name, "Advanced JSON editor. The whole file is validated before saving. Application settings require a restart. Keep __UNCHANGED_SECRET__ to preserve an existing password; enter a new password to replace it.");
    const text = node("textarea", undefined, "configuration-json"); text.rows = 24; text.spellcheck = false;
    text.value = JSON.stringify(JSON.parse(entry.document), null, 2); text.setAttribute("aria-label", `${entry.name} JSON`);
    text.addEventListener("input", () => markDirty()); editor.append(text);
    actions(editor, () => {
      try { JSON.parse(text.value); } catch { popup("Enter a valid JSON document"); return; }
      save(entry.name, text.value, () => editFile(state.files.find((item) => item.name === entry.name)), entry.revision);
    });
  }
  function initCatalog() {
    $(`${view}-refresh`).addEventListener("click", async () => {
      if (busy || !leave()) return;
      if (await load()) {
        dirty = false;
        if (view === "channels") editChannels();
        else $("configuration-editor").replaceChildren(node("p", "Select a profile, configuration or file."));
        message("");
      }
    });
    window.addEventListener("beforeunload", (event) => { if (dirty) { event.preventDefault(); event.returnValue = ""; } });
    load().then((loaded) => { if (loaded && view === "channels") editChannels(); });
    if (view === "channels") initLiveAudio();
  }
  function initNetwork() {
    const networkForms = [...document.querySelectorAll("[data-network-file]")];
    const networkDirty = new Set();
    let networkFiles = [], networkBusy = false;
    const networkDefaults = {
      "http.enabled": true, "https.enabled": true, "addresses.https_port": 8443,
      "https.certificate": "", "https.private_key": "", "advertised.ipv4": "127.0.0.1",
      "advertised.web_scheme": "auto", "advertised.http_port": 0, "advertised.https_port": 0,
      "advertised.rtsp_port": 0, "advertised.pullpoint_port": 0, "rtp.port_min": 50000,
      "rtp.port_max": 50199, "enabled": true, "interface_ipv4": ""
    };
    function networkMessage(text, failure = false) {
      $("network-message").textContent = text;
      $("network-message").className = `notice ${failure ? "error" : "success"}`;
      $("network-message").hidden = !text;
    }
    function networkLock(value) {
      networkBusy = value; $("network-workspace").inert = value; $("network-refresh").disabled = value;
    }
    async function loadNetwork() {
      const result = await loadConfiguration();
      for (const form of networkForms) {
        const file = form.dataset.networkFile;
        if (networkDirty.has(file)) continue;
        const entry = result.files.find((item) => item.name === file);
        networkFiles = networkFiles.filter((item) => item.name !== file).concat(entry);
        const document = JSON.parse(entry.document);
        for (const control of form.querySelectorAll("[data-network-path]")) {
          const path = control.dataset.networkPath;
          const value = path.split(".").reduce((value, key) => value?.[key], document) ?? networkDefaults[path] ?? "";
          if (control.type === "checkbox") control.checked = truth(value); else control.value = value;
        }
      }
      $("network-restart").hidden = !result.restart_required;
      $("network-restart").textContent = "Saved settings require an application restart. Reconnect to the new address if the port or allowed connections change.";
    }
    for (const form of networkForms) {
      form.addEventListener("input", () => { networkDirty.add(form.dataset.networkFile); networkMessage("Unsaved network settings."); });
      form.addEventListener("submit", async (event) => {
        event.preventDefault(); if (networkBusy) return;
        const file = form.dataset.networkFile;
        const entry = networkFiles.find((item) => item.name === file);
        if (!entry) { networkMessage("Reload network settings before saving.", true); return; }
        const document = JSON.parse(entry.document);
        for (const control of form.querySelectorAll("[data-network-path]")) {
          const path = control.dataset.networkPath.split(".");
          let parent = document;
          for (const key of path.slice(0, -1)) parent = parent[key] ??= {};
          parent[path.at(-1)] = control.type === "checkbox" ? control.checked : control.dataset.networkType === "number" ? Number(control.value) : control.value;
        }
        networkLock(true);
        try {
          const response = await window.adminFetch("/admin/api/configuration", {
            method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "configuration"},
            body: JSON.stringify({file, revision: entry.revision, document: JSON.stringify(document)}), signal: AbortSignal.timeout(20000)
          });
          const result = await response.json();
          if (!response.ok) { popup(result.message || result.error, result.validation_errors || []); networkMessage(result.message || result.error, true); return; }
          networkDirty.delete(file); await loadNetwork();
          networkMessage("Network settings saved. Restart the application to apply them; reconnect to the new address if needed.");
          if (result.restart_required) $("configuration-saved-dialog").showModal();
        } catch (error) { networkMessage(`Save could not be confirmed: ${error.message}. Reload to inspect saved settings.`, true); }
        finally { networkLock(false); }
      });
    }
    $("network-refresh").addEventListener("click", async () => {
      if (networkBusy || (networkDirty.size && !window.confirm("Discard unsaved network settings?"))) return;
      networkLock(true);
      try {
        networkDirty.clear(); await loadNetwork(); networkMessage("");
      } catch (error) { networkMessage(`Network settings unavailable: ${error.message}`, true); }
      finally { networkLock(false); }
    });
    window.addEventListener("beforeunload", (event) => { if (networkDirty.size) { event.preventDefault(); event.returnValue = ""; } });
    networkLock(true);
    loadNetwork().then(() => networkLock(false)).catch((error) => { networkLock(false); $("network-workspace").inert = true; networkMessage(`Network settings unavailable: ${error.message}`, true); });
  }
  let recordingTargets = [];
  let recordingBusy = false;
  let recordingRequest = 0;
  let recordingSnapshotLoaded = false;
  let archiveChannels = [];
  let archiveDate, archiveMonth, archiveWindow, archiveZoom;
  let archiveIntervals = [], archivePage = 0;
  const archivePageSize = 20;
  const civilDay = 86400000;
  const archiveSecond = 1000000n;
  const archiveHour = 3600000000n;
  const archiveMinWindow = 5n * archiveSecond;
  const archiveSteps = [1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 14400, 21600,
    28800, 43200, 86400, 172800].map((seconds) => BigInt(seconds) * archiveSecond);
  const archivePointerHint = "Scroll over the scale to zoom. Point at a segment for exact recording times.";
  const archiveMonthLabel = new Intl.DateTimeFormat(undefined, {month: "long", year: "numeric", timeZone: "UTC", calendar: "gregory"});
  const archiveDateLabel = new Intl.DateTimeFormat(undefined, {dateStyle: "full", timeZone: "UTC", calendar: "gregory"});
  const archiveWeekday = new Intl.DateTimeFormat(undefined, {weekday: "short", timeZone: "UTC"});
  const archiveTimeLabel = new Intl.DateTimeFormat(undefined, {
    hour: "2-digit", minute: "2-digit", hourCycle: "h23", timeZoneName: "shortOffset"
  });
  const archiveExactLabel = new Intl.DateTimeFormat(undefined, {
    hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23",
    numberingSystem: "latn", timeZoneName: "shortOffset"
  });
  function civilDate(year, month, day) {
    const date = new Date(0);
    date.setUTCFullYear(year, month, day);
    return date;
  }
  function localCivilDate(date) {
    return civilDate(date.getFullYear(), date.getMonth(), date.getDate());
  }
  function monthStart(date, offset = 0) {
    return civilDate(date.getUTCFullYear(), date.getUTCMonth() + offset, 1);
  }
  function dayBoundary(date) {
    return BigInt(Date.parse(date.toISOString().slice(0, -1))) * 1000n;
  }
  function parseArchiveTime(time) {
    const [, seconds, fraction = ""] = /^(.*T\d{2}:\d{2}:\d{2})(?:\.(\d{1,6}))?Z$/.exec(time);
    return BigInt(Date.parse(`${seconds}Z`)) * 1000n + BigInt(fraction.padEnd(6, "0"));
  }
  function archiveClockDate(time) {
    // Divide toward the preceding millisecond on both sides of the epoch.
    const remainder = (time % 1000n + 1000n) % 1000n;
    return new Date(Number((time - remainder) / 1000n));
  }
  function firstArchiveOverlap(spans, start) {
    // The API publishes a union of spans. Sorting by start also orders their ends.
    let first = 0, last = spans.length;
    while (first < last) {
      const mid = Math.floor((first + last) / 2);
      if (spans[mid].end <= start) first = mid + 1;
      else last = mid;
    }
    return first;
  }
  function latestArchiveDate(spans) {
    return localCivilDate(archiveClockDate(spans.at(-1).end - 1n));
  }
  function showArchiveDate(date) {
    archiveDate = date;
    archiveMonth = monthStart(date);
    archiveZoom = undefined;
    $("archive-window").value = "";
    archivePage = 0;
    renderArchive();
  }
  function selectedArchiveChannel() {
    return archiveChannels.find(({token}) => token === $("archive-channel").value);
  }
  function intervalCount(count) {
    if (!count) return "No footage";
    return count === 1 ? "1 recorded interval" : `${count} recorded intervals`;
  }
  function renderArchive() {
    const channel = selectedArchiveChannel();
    $("archive-browser").hidden = !channel;
    $("archive-latest").disabled = !channel?.spans.length;
    $("archive-status").textContent = channel ? intervalCount(channel.spans.length) : "No channels are available.";
    if (!channel) return;
    const spans = channel.spans;
    const label = archiveMonthLabel.format(archiveMonth);
    if ($("archive-month").textContent !== label) $("archive-month").textContent = label;
    const days = document.createDocumentFragment();
    const firstWeekday = (archiveMonth.getUTCDay() + 6) % 7;
    for (let day = 0; day < 7; ++day) {
      days.append(node("span", archiveWeekday.format(civilDate(2024, 0, 1 + day)), "archive-weekday"));
    }
    for (let day = 0; day < firstWeekday; ++day) days.append(node("span"));
    const nextMonth = monthStart(archiveMonth, 1);
    const focusedDate = $("archive-days").contains(document.activeElement) ? document.activeElement.dataset.date : "";
    for (let date = archiveMonth; date < nextMonth; date = new Date(+date + civilDay)) {
      const start = dayBoundary(date);
      const end = dayBoundary(new Date(+date + civilDay));
      const first = spans[firstArchiveOverlap(spans, start)];
      const covered = start < end && first !== undefined && first.start < end;
      const day = button(date.getUTCDate(), () => {
        showArchiveDate(date);
        $("archive-days").querySelector('[aria-pressed="true"]').focus();
      }, "archive-day");
      day.dataset.date = date.toISOString().slice(0, 10);
      day.dataset.covered = covered;
      day.setAttribute("aria-label", `${archiveDateLabel.format(date)}, ${covered ? "footage available" : "no footage"}`);
      day.setAttribute("aria-pressed", +date === +archiveDate);
      days.append(day);
    }
    $("archive-days").replaceChildren(days);
    if (focusedDate) $("archive-days").querySelector(`[data-date="${focusedDate}"]`)?.focus();
    renderArchiveTimeline(channel);
  }
  function archiveExactTime(time) {
    const date = archiveClockDate(time);
    const micros = (time % 1000000n + 1000000n) % 1000000n;
    const clock = archiveExactLabel.formatToParts(date).map(({type, value}) =>
      type === "second" ? `${value}.${String(micros).padStart(6, "0")}` : value).join("");
    return `${localCivilDate(date).toISOString().slice(0, 10)} ${clock}`;
  }
  function drawArchiveAxis(width, context) {
    const axis = $("archive-axis");
    const {dayStart, dayEnd, start, end} = archiveWindow;
    const duration = end - start;
    const endLabel = duration <= archiveHour / 4n ? archiveExactLabel : archiveTimeLabel;
    const startText = endLabel.format(archiveClockDate(start));
    const endText = endLabel.format(archiveClockDate(end));
    const offsetChanges = archiveClockDate(dayStart).getTimezoneOffset() !== archiveClockDate(dayEnd).getTimezoneOffset();
    const style = getComputedStyle(axis);
    context.font = `${style.fontSize} ${style.fontFamily}`;
    const startWidth = context.measureText(startText).width;
    const endWidth = context.measureText(endText).width;
    const labelWidth = Math.max(startWidth, endWidth) + 16;
    const major = archiveSteps.find((step) => Number(step) * width >= labelWidth * Number(duration))
      || archiveSteps.at(-1);
    const minor = archiveSteps.findLast((step) => step < major && major % step === 0n) || major;
    const ticks = document.createDocumentFragment();
    ticks.append(node("span", startText, "archive-tick-start"));
    let first = dayStart + (start - dayStart) / minor * minor;
    if (first <= start) first += minor;
    for (let time = first; time < end; time += minor) {
      const position = Number(time - start) / Number(duration);
      const aligned = (time - dayStart) % major === 0n;
      const tick = node("span", "", aligned ? "archive-tick-major" : "archive-tick-minor");
      tick.style.left = `${position * 100}%`;
      if (aligned) {
        const format = major < 60n * archiveSecond ? archiveExactLabel : archiveTimeLabel;
        const text = format.formatToParts(archiveClockDate(time))
          .filter(({type}) => offsetChanges || type !== "timeZoneName")
          .map(({value}) => value).join("").trim();
        const halfWidth = context.measureText(text).width / 2;
        if (position * width - halfWidth >= startWidth + 8
            && position * width + halfWidth <= width - endWidth - 8) tick.textContent = text;
      }
      ticks.append(tick);
    }
    ticks.append(node("span", endText, "archive-tick-end"));
    axis.replaceChildren(ticks);
  }
  function drawArchivePlot() {
    const canvas = $("archive-plot");
    const {width, height} = canvas.getBoundingClientRect();
    if (!width || !height || !archiveWindow) return;
    canvas.width = Math.round(width * window.devicePixelRatio);
    canvas.height = Math.round(height * window.devicePixelRatio);
    const context = canvas.getContext("2d");
    context.fillStyle = getComputedStyle(canvas).color;
    const {start, end} = archiveWindow;
    const scale = canvas.width / Number(end - start);
    for (const interval of archiveIntervals) {
      context.fillRect(Number(interval.start - start) * scale, 0,
        Number(interval.end - interval.start) * scale, canvas.height);
    }
    drawArchiveAxis(width, context);
  }
  function archivePointerFraction(event) {
    const {left, width} = $("archive-plot").getBoundingClientRect();
    return Math.max(0, Math.min(1, (event.clientX - left) / width));
  }
  function showArchivePointer(event) {
    const {start, end} = archiveWindow;
    const time = start + BigInt(Math.round(Number(end - start) * archivePointerFraction(event)));
    const spans = selectedArchiveChannel().spans;
    const span = spans[firstArchiveOverlap(spans, time)];
    $("archive-pointer").textContent = span && span.start <= time && time < end
      ? `${archiveExactTime(span.start)} – ${archiveExactTime(span.end)}`
      : archiveExactTime(time);
  }
  function changeArchiveScale(factor, anchor, pan = 0) {
    const {dayStart, dayEnd, start, end} = archiveWindow;
    const duration = end - start;
    const dayDuration = dayEnd - dayStart;
    const minimum = dayDuration < archiveMinWindow ? dayDuration : archiveMinWindow;
    let width = BigInt(Math.round(Number(duration) * factor));
    if (width > dayDuration) width = dayDuration;
    if (width < minimum) width = minimum;
    let left = start + BigInt(Math.round(Number(duration - width) * anchor + Number(duration) * pan));
    if (left < dayStart) left = dayStart;
    if (left + width > dayEnd) left = dayEnd - width;
    if (left === start && left + width === end) return;
    archiveZoom = width === dayDuration ? undefined : {start: left, end: left + width};
    const select = $("archive-window");
    select.querySelector('[value="custom"]').hidden = !archiveZoom;
    select.value = archiveZoom ? "custom" : "";
    archivePage = 0;
    renderArchiveWindow(selectedArchiveChannel(), dayStart, dayEnd, left, left + width);
  }
  function renderArchiveDetails() {
    const intervals = $("archive-intervals");
    const lastPage = Math.max(0, Math.ceil(archiveIntervals.length / archivePageSize) - 1);
    archivePage = Math.min(archivePage, lastPage);
    const first = archivePage * archivePageSize;
    const end = Math.min(first + archivePageSize, archiveIntervals.length);
    intervals.start = first + 1;
    intervals.replaceChildren(...archiveIntervals.slice(first, end).map(({start, end}) => {
      const item = node("li");
      item.append(node("span", archiveExactTime(start)), " – ", node("span", archiveExactTime(end)));
      return item;
    }));
    $("archive-page").textContent = archiveIntervals.length
      ? `${first + 1}–${end} of ${archiveIntervals.length} intervals` : "No recorded intervals in this window.";
    $("archive-previous-page").disabled = archivePage === 0;
    $("archive-next-page").disabled = archivePage === lastPage;
  }
  function renderArchiveTimeline(channel) {
    $("archive-date").textContent = archiveDateLabel.format(archiveDate);
    const dayStart = dayBoundary(archiveDate);
    const dayEnd = dayBoundary(new Date(+archiveDate + civilDay));
    const select = $("archive-window");
    const selected = select.value;
    const options = [node("option", "Full day")];
    options[0].value = "";
    for (let start = dayStart; start < dayEnd; start += archiveHour) {
      const end = start + archiveHour < dayEnd ? start + archiveHour : dayEnd;
      const option = node("option", `${archiveTimeLabel.format(archiveClockDate(start))} – ${archiveTimeLabel.format(archiveClockDate(end))}`);
      option.value = String(start);
      options.push(option);
    }
    const custom = node("option", "Custom range");
    custom.value = "custom";
    custom.hidden = !archiveZoom;
    options.push(custom);
    select.replaceChildren(...options);
    select.value = archiveZoom ? "custom" : (options.some(({value}) => value === selected && value !== "custom") ? selected : "");
    const start = archiveZoom?.start ?? (select.value ? BigInt(select.value) : dayStart);
    const end = archiveZoom?.end ?? (select.value && start + archiveHour < dayEnd ? start + archiveHour : dayEnd);
    renderArchiveWindow(channel, dayStart, dayEnd, start, end);
  }
  function renderArchiveWindow(channel, dayStart, dayEnd, start, end) {
    archiveWindow = {dayStart, dayEnd, start, end};
    archiveIntervals = [];
    if (start < end) {
      const spans = channel.spans;
      for (let index = firstArchiveOverlap(spans, start); index < spans.length && spans[index].start < end; ++index) {
        const span = spans[index];
        archiveIntervals.push({start: span.start > start ? span.start : start, end: span.end < end ? span.end : end});
      }
    }
    const seconds = Number(end - start) / Number(archiveSecond);
    const fullDay = start === dayStart && end === dayEnd;
    const unit = seconds >= 3600 || fullDay ? "hour" : (seconds >= 60 ? "minute" : "second");
    const duration = seconds / {hour: 3600, minute: 60, second: 1}[unit];
    const coverage = archiveIntervals.length ? intervalCount(archiveIntervals.length)
      : (fullDay ? "No footage on this date" : "No footage in this window");
    $("archive-window-status").textContent =
      `${coverage} · ${Number(duration.toFixed(2))} elapsed ${duration === 1 ? unit : unit + "s"}`;
    $("archive-chart").hidden = !seconds;
    $("archive-earlier").disabled = start === dayStart;
    $("archive-later").disabled = end === dayEnd;
    $("archive-zoom-out").disabled = fullDay;
    $("archive-zoom-in").disabled = end - start <= archiveMinWindow;
    $("archive-pointer").textContent = archivePointerHint;
    drawArchivePlot();
    renderArchiveDetails();
  }
  function updateArchive(channels, jobs) {
    const select = $("archive-channel");
    const selected = select.value;
    archiveChannels = channels.map(({token, name}) => {
      const spans = array(jobs.get(token)?.coverage).map(({start, end}) => ({
        start: parseArchiveTime(start), end: parseArchiveTime(end)
      }));
      spans.sort((left, right) => left.start < right.start ? -1 : Number(left.start > right.start));
      return {token, name, spans};
    });
    select.replaceChildren(...archiveChannels.map(({token, name}) => {
      const option = node("option", name);
      option.value = token;
      return option;
    }));
    select.disabled = !archiveChannels.length;
    const retained = archiveChannels.find(({token}) => token === selected);
    const channel = retained || archiveChannels.find(({spans}) => spans.length) || archiveChannels[0];
    select.value = channel?.token || "";
    if (retained) renderArchive();
    else showArchiveDate(channel?.spans.length ? latestArchiveDate(channel.spans) : localCivilDate(new Date()));
  }
  function recordingSelection() {
    const all = $("recordings-select-all");
    const eligible = recordingTargets.filter(({check}) => !check.disabled);
    const count = eligible.filter(({check}) => check.checked).length;
    all.disabled = eligible.length === 0;
    all.checked = eligible.length > 0 && count === eligible.length;
    all.indeterminate = count > 0 && count < eligible.length;
  }
  async function saveRecordings(command, success) {
    if (recordingBusy) return;
    recordingBusy = true;
    ++recordingRequest;
    $("recordings-refresh").disabled = true;
    $("recordings-fill").inert = true;
    $("recordings-jobs").inert = true;
    try {
      const response = await window.adminFetch("/admin/api/recordings", {
        method: "POST", headers: {"Content-Type": "application/json", "X-ONVIF-Admin": "recordings"},
        body: JSON.stringify(command), signal: AbortSignal.timeout(10000)
      });
      const result = await response.json();
      if (!response.ok) throw new Error(result.error || `HTTP ${response.status}`);
      await loadRecordings();
      message(success);
    } catch (error) {
      message(error.message, true);
    } finally {
      recordingBusy = false;
      $("recordings-refresh").disabled = false;
      $("recordings-fill").inert = false;
      $("recordings-jobs").inert = false;
    }
  }
  async function loadRecordings() {
    const request = ++recordingRequest;
    const status = $("archive-load-status");
    try {
      const response = await window.adminFetch("/admin/api/recordings", {cache: "no-store", signal: AbortSignal.timeout(10000)});
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      const result = await response.json();
      if (request !== recordingRequest) return;
      renderRecordingSnapshot(result);
      recordingSnapshotLoaded = true;
      status.hidden = true;
    } catch (error) {
      if (request !== recordingRequest) return;
      status.textContent = recordingSnapshotLoaded
        ? `Coverage refresh failed (${error.message}). Displayed coverage is stale.`
        : `Archive coverage could not be loaded (${error.message}).`;
      status.hidden = false;
      $("archive-status").hidden = !recordingSnapshotLoaded;
    }
  }
  function renderRecordingSnapshot(result) {
    const channels = array(result.channels);
    const jobs = new Map(array(result.jobs).map((job) => [job.channel, job]));
    const target = $("recordings-jobs"); target.replaceChildren();
    for (const job of jobs.values()) {
      if (!channels.some((channel) => channel.token === job.channel))
        channels.push({token: job.channel, name: job.name, profiles: []});
    }
    recordingTargets = [];
    for (const channel of channels) {
      const job = jobs.get(channel.token);
      const row = node("tr");
      row.dataset.channel = channel.token;
      const select = node("select"); select.setAttribute("aria-label", `Stream for ${channel.name}`);
      for (const stream of array(channel.profiles)) {
        const option = node("option", stream.name); option.value = stream.token; select.append(option);
      }
      if (job) {
        if (![...select.options].some((item) => item.value === job.profile)) {
          const option = node("option", `${job.profile} (unavailable)`); option.value = job.profile; select.append(option);
        }
        select.value = job.profile; select.disabled = true;
      }
      const selected = node("td"); selected.append(select);
      const active = job?.mode === "Active";
      const action = node("td", undefined, "recording-actions");
      const submit = button(active ? "Stop" : "Start", () => saveRecordings(
        {action: active ? "stop" : "start", channel: channel.token, profile: select.value},
        active ? "Recording stopped." : "Recording started."));
      submit.disabled = !active && !array(channel.profiles).some((stream) => !job || stream.token === job.profile);
      action.append(submit);
      if (job) action.append(button("Clear footage", () => {
        if (window.confirm(`Clear all recorded footage for ${channel.name}?`))
          saveRecordings({action: "clear", channel: channel.token}, `Cleared footage for ${channel.name}.`);
      }, "danger"));
      const check = node("input");
      check.type = "checkbox"; check.disabled = !job && !select.value;
      check.setAttribute("aria-label", `Select ${channel.name}`);
      check.addEventListener("change", recordingSelection);
      const selection = node("td"); selection.append(check);
      recordingTargets.push({channel: channel.token, select, check});
      const coverage = node("td", intervalCount(array(job?.coverage).length));
      const settings = job?.template;
      const template = settings?.kind === "randomized"
        ? `Randomized · ${settings.recordingMin}–${settings.recordingMax}s recording, ${settings.gapMin}–${settings.gapMax}s gap`
        : (job ? "Continuous" : "—");
      const state = job?.state && job.state !== job.mode ? `${job.mode} · ${job.state}` : job?.mode || "Idle";
      row.append(selection, node("th", channel.name), selected, node("td", state),
        node("td", template), coverage, action);
      target.append(row);
    }
    recordingSelection();
    updateArchive(channels, jobs);
    $("archive-status").hidden = false;
  }
  function initRecordings() {
    $("archive-channel").addEventListener("change", () => {
      archivePage = 0;
      renderArchive();
    });
    $("archive-latest").addEventListener("click", () => {
      showArchiveDate(latestArchiveDate(selectedArchiveChannel().spans));
    });
    for (const [direction, offset] of [["previous", -1], ["next", 1]]) {
      $(`archive-${direction}-month`).addEventListener("click", () => {
        archiveMonth = monthStart(archiveMonth, offset);
        renderArchive();
      });
    }
    $("archive-window").addEventListener("change", () => {
      if ($("archive-window").value === "custom") return;
      archiveZoom = undefined;
      archivePage = 0;
      renderArchiveTimeline(selectedArchiveChannel());
    });
    $("archive-zoom-in").addEventListener("click", () => changeArchiveScale(0.5, 0.5));
    $("archive-zoom-out").addEventListener("click", () => changeArchiveScale(2, 0.5));
    $("archive-earlier").addEventListener("click", () => changeArchiveScale(1, 0, -0.5));
    $("archive-later").addEventListener("click", () => changeArchiveScale(1, 0, 0.5));
    $("archive-scale").addEventListener("wheel", (event) => {
      if (event.ctrlKey || !event.deltaY) return;
      event.preventDefault();
      const delta = event.deltaY * [1, 16, 800][event.deltaMode];
      const factor = Math.exp(Math.max(-1, Math.min(1, delta * 0.005)));
      changeArchiveScale(factor, archivePointerFraction(event));
      showArchivePointer(event);
    }, {passive: false});
    $("archive-plot").addEventListener("pointermove", showArchivePointer);
    $("archive-scale").addEventListener("pointerleave", () => { $("archive-pointer").textContent = archivePointerHint; });
    for (const [direction, offset] of [["previous", -1], ["next", 1]]) {
      $(`archive-${direction}-page`).addEventListener("click", (event) => {
        archivePage += offset;
        renderArchiveDetails();
        if (event.currentTarget.disabled) {
          $(`archive-${offset > 0 ? "previous" : "next"}-page`).focus();
        }
      });
    }
    new ResizeObserver(drawArchivePlot).observe($("archive-plot"));
    const zone = Intl.DateTimeFormat().resolvedOptions().timeZone || "your browser’s local time zone";
    $("recordings-timezone").textContent = zone;
    $("archive-zone").textContent = zone;
    $("recordings-refresh").addEventListener("click", loadRecordings);
    $("recordings-select-all").addEventListener("change", (event) => {
      for (const {check} of recordingTargets) if (!check.disabled) check.checked = event.target.checked;
      recordingSelection();
    });
    $("recordings-template").addEventListener("change", () => {
      const randomized = $("recordings-template").value === "randomized";
      $("recordings-bounds").hidden = !randomized;
      for (const input of $("recordings-bounds").querySelectorAll("input")) input.disabled = !randomized;
    });
    $("recordings-fill").addEventListener("submit", (event) => {
      event.preventDefault();
      const channels = recordingTargets.filter(({check}) => check.checked && !check.disabled)
        .map(({channel, select}) => ({channel, profile: select.value}));
      if (!channels.length) return message("Select at least one channel.", true);
      const start = new Date($("recordings-start").value), end = new Date($("recordings-end").value);
      if (!(start < end) || end > new Date()) return message("Choose a positive period that ends in the past.", true);
      const template = {kind: $("recordings-template").value};
      if (template.kind === "randomized") Object.assign(template, {
        recordingMin: $("recording-min").valueAsNumber, recordingMax: $("recording-max").valueAsNumber,
        gapMin: $("gap-min").valueAsNumber, gapMax: $("gap-max").valueAsNumber
      });
      saveRecordings({action: "fill", start: start.toISOString(), end: end.toISOString(), template, channels}, "Historical footage saved.");
    });
    loadRecordings();
  }
  if (view === "network") initNetwork();
  else if (view === "recordings") initRecordings();
  else initCatalog();
})();
