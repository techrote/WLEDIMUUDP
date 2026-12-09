"use strict";

(() => {
  const $ = (id) => document.getElementById(id);
  const TAU = Math.PI * 2;
  const profiles = {
    balanced: { title: "Balanced reference", short: "Balanced", symbol: "≋", color: "#a2b0bf", sub: "Accepted legacy response", note: "The accepted Balanced-v1 reference keeps its original motion extractor and mapping constants." },
    ambient: { title: "Ambient flow", short: "Ambient flow", symbol: "∿", color: "#71e0cd", sub: "Slow, connected movement", note: "Gentle motion sustains overlapping spectral layers; release follows a smooth, longer decay." },
    performance: { title: "Kinetic performance", short: "Performance", symbol: "↗", color: "#6eaff6", sub: "Flicks, spins and gesture accents", note: "Rotation, translation and qualified gestures create an articulated handheld instrument." },
    percussion: { title: "Motion percussion", short: "Percussion", symbol: "⋮", color: "#f7b375", sub: "Impacts and detected rhythm", note: "Impacts excite transient voices. Qualified motion cycles add rhythm without a free-running beat." },
    orientation: { title: "Orientation field", short: "Orientation", symbol: "◌", color: "#d9a5ea", sub: "Quiet, deliberate tilt control", note: "An explicit position instrument: confident tilt can sustain a low synthetic level. Neutral tilt has a deadband." },
  };
  const packetFields = [
    [0, 6, "header", () => "00002\\0"],
    [6, 2, "reserved1", () => "0, 0"],
    [8, 4, "sampleRaw", (p) => floatText(p.sampleRaw)],
    [12, 4, "sampleSmth", (p) => floatText(p.sampleSmth)],
    [16, 1, "samplePeak", (p) => String(p.samplePeak)],
    [17, 1, "reserved2", () => "0"],
    [18, 16, "fftResult[16]", (p) => p.fftResult.join(", ")],
    [34, 2, "reserved3", () => "0"],
    [36, 4, "FFT_Magnitude", (p) => floatText(p.FFT_Magnitude)],
    [40, 4, "FFT_MajorPeak", (p) => floatText(p.FFT_MajorPeak)],
  ];
  const state = {
    info: null, trace: null, renderedTrace: null, run: null, comparison: null,
    profile: "performance", time: 0, playing: false, looping: true, speed: 1,
    view: "ribbon", busy: false, pending: false, needsReplay: false, revision: 0,
    requestRevision: 0, debounce: 0, lastAnimation: 0, dirty: true, packetKey: "",
    recording: false, recordStart: 0, recordRows: [], nextPadSample: 400,
    lastLiveRequest: 0, pad: { targetX: 0, targetY: 0, roll: 0, pitch: 0, spin: false, strikes: [] },
  };

  function floatText(value) {
    if (!Number.isFinite(value)) return "—";
    return Number(value.toPrecision(9)).toString();
  }
  function text(id, value) { $(id).textContent = value; }
  function notice(message, kind = "") {
    text("notice", message);
    $("notice").className = "notice" + (kind ? " " + kind : "");
  }
  function duration() { return state.run ? state.run.summary.duration_us / 1e6 : 0; }
  function config() {
    return {
      profile: state.profile, sensitivity: Number($("sensitivity").value),
      gain: Number($("gain").value), response: Number($("response").value),
      spectral_motion: Number($("spectralMotion").value), rate_hz: Number($("rate").value),
      calibration: $("calibration").value,
    };
  }
  function network() {
    if (!$("outageEnabled").checked) return { outage_start_s: 0, outage_end_s: 0 };
    const start = Number($("outageStart").value), end = Number($("outageEnd").value);
    if (!Number.isFinite(start) || !Number.isFinite(end) || start < 0 || end <= start || end > 120) {
      throw new Error("An enabled outage needs 0 ≤ From < Until ≤ 120 seconds.");
    }
    return { outage_start_s: start, outage_end_s: end };
  }
  function updateReadouts() {
    text("sensitivityValue", Number($("sensitivity").value).toFixed(2) + "×");
    text("gainValue", Number($("gain").value).toFixed(2) + "×");
    text("responseValue", Number($("response").value).toFixed(2) + "×");
    text("spectralMotionValue", Math.round(Number($("spectralMotion").value) * 100) + "%");
    const balanced = state.profile === "balanced";
    for (const id of ["sensitivity", "gain", "response", "spectralMotion"]) {
      $(id).disabled = balanced || (id === "sensitivity" && state.profile === "orientation");
    }
    text("controlNote", balanced
      ? "Balanced-v1 preserves its accepted constants. These four controls are inactive, including gain."
      : state.profile === "orientation"
        ? "Sensitivity is inactive for absolute tilt. Gain, response and spectral movement remain active."
        : "Controls change the native mapping. Higher response means faster envelopes.");
  }
  function controlsReady() {
    const ready = !!state.run && !state.pending && !state.recording;
    for (const id of ["exportExperiment", "exportTrace", "exportReplay", "exportPackets", "copyHex", "exportFirmware"]) {
      $(id).disabled = !ready || (["copyHex", "exportPackets"].includes(id) && state.run.frames.length === 0);
    }
    $("compare").disabled = !ready || state.busy;
    $("play").disabled = !state.run || state.recording || state.run.frames.length === 0;
    $("rewind").disabled = !state.run || state.recording;
    $("scrub").disabled = !state.run || state.recording;
    $("generate").disabled = state.recording || !state.info;
    $("importTrace").disabled = state.recording || !state.info;
  }

  async function api(path, data) {
    const options = data === undefined ? {} : {
      method: "POST",
      headers: { "Content-Type": "application/json", "X-Kinetic-Token": state.info.token },
      body: JSON.stringify(data),
    };
    const response = await fetch(path, options);
    const answer = await response.json();
    if (!response.ok) throw new Error(answer.error || "The local evaluator could not complete this operation.");
    return answer;
  }

  function applyProfile(slug, replay = true) {
    if (!profiles[slug]) return;
    state.profile = slug;
    text("instrumentTitle", profiles[slug].title);
    text("profileNote", profiles[slug].note);
    for (const button of $("profileButtons").querySelectorAll("button")) {
      button.setAttribute("aria-pressed", String(button.dataset.profile === slug));
    }
    updateReadouts();
    if (replay && state.trace) scheduleReplay();
  }

  function scheduleReplay() {
    ++state.revision;
    state.pending = true;
    state.comparison = null;
    $("comparisonPanel").hidden = true;
    controlsReady();
    clearTimeout(state.debounce);
    state.debounce = setTimeout(() => replayTrace(), 180);
  }

  async function replayTrace(live = false) {
    if (!state.trace || !state.info) return;
    if (state.busy) {
      state.needsReplay = true;
      return;
    }
    state.busy = true;
    state.pending = true;
    state.needsReplay = false;
    const revision = state.revision;
    const trace = state.trace;
    const requested = config();
    if (!live) notice("Running the shared C++ motion, mapping and packet pipeline…");
    controlsReady();
    try {
      const model = network();
      const result = await api("/api/replay", { trace, config: requested, network: model });
      if (revision !== state.revision) {
        state.needsReplay = true;
        return;
      }
      state.run = result;
      state.renderedTrace = trace;
      state.pending = false;
      state.packetKey = "";
      state.time = live ? result.summary.duration_us / 1e6 : Math.min(Math.max(0, state.time), result.summary.duration_us / 1e6);
      $("scrub").max = String(result.summary.duration_us / 1e6);
      updateEvidence();
      updateSummary();
      sourceBadge(result.source.kind);
      text("traceCaption", trace.title + " · " + result.summary.source_samples.toLocaleString() + " sensor samples");
      if (!result.summary.calibrated) {
        notice("No accepted calibration yet. Use a trace with a stationary lead-in or explicitly select reference calibration.", "error");
      } else if (live) {
        notice("Recording synthetic pad input. The current readouts are produced by the native engine.", "ok");
      } else {
        notice("Native replay ready. Exact generated bytes are shown below; no UDP packets have been sent.", "ok");
      }
      state.dirty = true;
    } catch (error) {
      if (revision === state.revision) {
        state.pending = true;
        notice(error.message, "error");
      }
    } finally {
      state.busy = false;
      controlsReady();
      if (state.needsReplay) {
        state.needsReplay = false;
        setTimeout(() => replayTrace(state.recording), 50);
      }
    }
  }

  async function loadScore() {
    if (!state.info || state.recording) return;
    state.playing = false;
    text("play", "Play");
    state.pending = true;
    const revision = ++state.revision;
    controlsReady();
    notice("Preparing a reproducible synthetic sensor score…");
    try {
      const answer = await api("/api/generate", {
        score: $("score").value, duration_s: Number($("duration").value),
        intensity: Number($("intensity").value), tempo_bpm: Number($("tempo").value),
        seed: Number($("seed").value),
      });
      if (revision !== state.revision) return;
      state.trace = answer.trace;
      state.time = 4;
      state.comparison = null;
      $("comparisonPanel").hidden = true;
      await replayTrace();
    } catch (error) { notice(error.message, "error"); }
  }

  function sourceBadge(kind) {
    const labels = { synthetic: "SYNTHETIC IMU SOURCE", captured: "CAPTURED IMU TRACE", unknown: "UNCLASSIFIED IMPORT" };
    $("sourceBadge").className = "pill " + (kind in labels ? kind : "unknown");
    text("sourceBadge", labels[kind] || labels.unknown);
  }

  function frameAt(time) {
    if (!state.run || !state.run.frames.length) return null;
    const frames = state.run.frames;
    const target = time * 1e6;
    if (target < frames[0].t_us) return null;
    let low = 0, high = frames.length - 1;
    while (low < high) {
      const mid = Math.ceil((low + high) / 2);
      if (frames[mid].t_us <= target) low = mid; else high = mid - 1;
    }
    return frames[low];
  }

  function frameIsCurrent(frame) {
    return !!frame && !!state.run && state.time * 1e6 - frame.t_us <= state.run.summary.packet_period_us * 1.5;
  }

  function canvasContext(canvas) {
    const bounds = canvas.getBoundingClientRect();
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const width = Math.max(1, Math.round(bounds.width));
    const height = Math.max(1, Math.round(bounds.height));
    if (canvas.width !== Math.round(width * dpr) || canvas.height !== Math.round(height * dpr)) {
      canvas.width = Math.round(width * dpr);
      canvas.height = Math.round(height * dpr);
    }
    const context = canvas.getContext("2d");
    context.setTransform(dpr, 0, 0, dpr, 0, 0);
    context.clearRect(0, 0, width, height);
    return { context, width, height };
  }

  function rounded(context, x, y, width, height, radius) {
    const r = Math.min(radius, width / 2, height / 2);
    context.beginPath();
    context.moveTo(x + r, y);
    context.lineTo(x + width - r, y);
    context.quadraticCurveTo(x + width, y, x + width, y + r);
    context.lineTo(x + width, y + height - r);
    context.quadraticCurveTo(x + width, y + height, x + width - r, y + height);
    context.lineTo(x + r, y + height);
    context.quadraticCurveTo(x, y + height, x, y + height - r);
    context.lineTo(x, y + r);
    context.quadraticCurveTo(x, y, x + r, y);
    context.closePath();
  }

  function bandColor(index, light = 62, alpha = 1) {
    return "hsla(" + (174 + index * 7.6) + ",78%," + light + "%," + alpha + ")";
  }

  function drawLights(frame) {
    const { context: c, width: w, height: h } = canvasContext($("lightView"));
    const background = c.createRadialGradient(w * 0.53, h * 0.45, 1, w * 0.53, h * 0.45, w * 0.6);
    background.addColorStop(0, "#15303b"); background.addColorStop(0.6, "#0b1825"); background.addColorStop(1, "#09121e");
    c.fillStyle = background; c.fillRect(0, 0, w, h);
    const packet = frame ? frame.packet : null;
    const bands = packet ? packet.fftResult : Array(16).fill(0);
    const feature = frame ? frame.features : null;
    const level = packet ? packet.sampleSmth / 255 : 0;
    const orient = feature ? feature.orientation : [0, 0, 1];
    // Generic diagrammatic lighting, deliberately not an implementation or
    // prediction of any stock-WLED effect.
    c.lineWidth = 1; c.strokeStyle = "#29424d65";
    for (let i = 0; i < 4; i++) {
      c.beginPath(); c.moveTo(28, h * 0.27 + i * h * 0.14); c.lineTo(w - 28, h * 0.27 + i * h * 0.14); c.stroke();
    }
    if (state.view === "ribbon") {
      const count = 48, spacing = (w - 70) / count;
      for (let i = 0; i < count; i++) {
        const band = Math.floor(i / count * 16);
        const energy = bands[band] / 254;
        const x = 35 + i * spacing;
        const wave = Math.sin(i * 0.16 + orient[0] * 2 + state.time * level * 0.38);
        const y = h * 0.47 + wave * (10 + level * 28) + orient[1] * 20;
        const height = 12 + energy * 59;
        c.shadowColor = bandColor(band, 60, 0.8); c.shadowBlur = energy * 24;
        c.fillStyle = bandColor(band, 22 + energy * 48, 0.18 + energy * 0.8);
        rounded(c, x, y - height / 2, Math.max(2, spacing - 3), height, 3); c.fill();
      }
    } else {
      const radius = Math.min(w * 0.3, h * 0.37);
      for (let i = 0; i < 64; i++) {
        const band = Math.floor(i / 4);
        const energy = bands[band] / 254;
        const angle = i / 64 * TAU + orient[0] * 0.65;
        const rx = radius + energy * 15;
        const x = w * 0.5 + Math.cos(angle) * rx;
        const y = h * 0.46 + Math.sin(angle) * rx * (0.65 + orient[2] * 0.12);
        c.shadowColor = bandColor(band, 60, 0.8); c.shadowBlur = energy * 22;
        c.fillStyle = bandColor(band, 25 + energy * 48, 0.2 + energy * 0.75);
        c.beginPath(); c.arc(x, y, 2 + energy * 3.8, 0, TAU); c.fill();
      }
      c.shadowBlur = 0;
      c.strokeStyle = "#82c9ca30"; c.lineWidth = 1;
      c.beginPath(); c.ellipse(w * 0.5, h * 0.46, radius * 0.57, radius * 0.34, orient[1] * 0.3, 0, TAU); c.stroke();
    }
    c.shadowBlur = 0;
    if (!packet) {
      c.font = "10px ui-monospace,Consolas,monospace"; c.fillStyle = "#7898ad"; c.textAlign = "center";
      c.fillText(state.run ? "CALIBRATION / NO GENERATED FRAME" : "NATIVE REPLAY NOT YET LOADED", w / 2, h * 0.78);
    } else if (!frameIsCurrent(frame)) {
      c.font = "10px ui-monospace,Consolas,monospace"; c.fillStyle = "#a6bdce"; c.textAlign = "center";
      c.fillText("HISTORICAL PACKET · no new frame at this time", w / 2, h * 0.86);
    }
  }

  function drawSpectrum(frame) {
    const { context: c, width: w, height: h } = canvasContext($("spectrum"));
    const left = 34, right = 16, top = 24, bottom = 31;
    const chartWidth = w - left - right, chartHeight = h - top - bottom;
    c.font = "8px ui-monospace,Consolas,monospace"; c.textAlign = "right";
    for (const value of [0, 64, 128, 192, 254]) {
      const y = top + chartHeight * (1 - value / 254);
      c.strokeStyle = "#26405070"; c.lineWidth = 1; c.beginPath(); c.moveTo(left, y); c.lineTo(w - right, y); c.stroke();
      c.fillStyle = "#53778f"; c.fillText(String(value), left - 7, y + 3);
    }
    const bands = frame ? frame.packet.fftResult : Array(16).fill(0);
    const stride = chartWidth / 16;
    for (let i = 0; i < 16; i++) {
      const height = chartHeight * bands[i] / 254;
      const x = left + i * stride + stride * 0.16, y = top + chartHeight - height;
      const gradient = c.createLinearGradient(0, top, 0, top + chartHeight);
      gradient.addColorStop(0, bandColor(i, 70)); gradient.addColorStop(1, bandColor(i, 35));
      c.fillStyle = gradient; rounded(c, x, y, stride * 0.68, Math.max(1, height), 2); c.fill();
      c.fillStyle = "#88a5b9"; c.textAlign = "center";
      c.fillText(String(i), left + (i + 0.5) * stride, h - 13);
      c.fillStyle = "#c6d9e5";
      c.fillText(String(bands[i]), left + (i + 0.5) * stride, Math.max(top - 6, y - 6));
    }
    text("centroid", frame ? Math.round(frame.packet.FFT_MajorPeak).toLocaleString() + " synthetic Hz" : "—");
    text("spectrumAccessible", bands.map((value, index) => "Band " + index + ": " + value).join("; "));
  }

  function plotLine(c, frames, durationUs, key, color, left, top, width, height, alpha = 1, periodUs = 20000) {
    if (!frames.length) return;
    c.strokeStyle = color; c.globalAlpha = alpha; c.lineWidth = key === "sampleSmth" ? 1.9 : 1;
    c.beginPath();
    frames.forEach((frame, index) => {
      const x = left + width * frame.t_us / Math.max(1, durationUs);
      const y = top + height * (1 - Math.min(255, frame.packet[key]) / 255);
      if (index === 0 || frame.t_us - frames[index - 1].t_us > periodUs * 1.5) c.moveTo(x, y);
      else c.lineTo(x, y);
    });
    c.stroke(); c.globalAlpha = 1;
  }

  function drawTimeline() {
    const { context: c, width: w, height: h } = canvasContext($("timeline"));
    const left = 44, right = 20, top = 20, bottom = 27;
    const cw = w - left - right, ch = h - top - bottom;
    c.font = "8px ui-monospace,Consolas,monospace";
    for (const value of [0, 128, 255]) {
      const y = top + ch * (1 - value / 255);
      c.strokeStyle = "#263e4e"; c.beginPath(); c.moveTo(left, y); c.lineTo(w - right, y); c.stroke();
      c.fillStyle = "#56768e"; c.textAlign = "right"; c.fillText(String(value), left - 9, y + 3);
    }
    if (!state.run) return;
    const total = Math.max(state.run.summary.duration_us, 1);
    const model = state.run.network;
    if (model.outage_end_s > 0) {
      c.fillStyle = "#cd91501c";
      const x = left + cw * model.outage_start_s * 1e6 / total;
      const width = cw * (model.outage_end_s - model.outage_start_s) * 1e6 / total;
      c.fillRect(x, top, width, ch);
      c.fillStyle = "#af8e69"; c.textAlign = "left"; c.fillText("modelled outage", x + 4, top + 10);
    }
    const first = state.run.frames[0];
    if (first && first.t_us > 0) {
      c.fillStyle = "#31475842"; c.fillRect(left, top, cw * first.t_us / total, ch);
    }
    plotLine(c, state.run.frames, total, "sampleRaw", "#6eaff6", left, top, cw, ch, 0.52, state.run.summary.packet_period_us);
    plotLine(c, state.run.frames, total, "sampleSmth", "#71e0cd", left, top, cw, ch, 1, state.run.summary.packet_period_us);
    for (const event of state.run.events) {
      if (event.event === "calibration") continue;
      const x = left + cw * event.t_us / total;
      c.fillStyle = event.event === "gesture" ? "#f7b375" : "#a17bc5";
      c.fillRect(x - 1, h - bottom + 4, 2, 5);
    }
    for (let i = 0; i <= 6; i++) {
      const seconds = i * total / 6e6;
      const x = left + cw * i / 6;
      c.fillStyle = "#56768e"; c.textAlign = i === 0 ? "left" : i === 6 ? "right" : "center";
      c.fillText(seconds.toFixed(1) + "s", x, h - 7);
    }
    const cursorX = left + cw * state.time * 1e6 / total;
    c.strokeStyle = "#c9e2e9bb"; c.lineWidth = 1; c.beginPath(); c.moveTo(cursorX, top - 5); c.lineTo(cursorX, h - bottom + 9); c.stroke();
    const selected = frameAt(state.time);
    if (selected) {
      const y = top + ch * (1 - selected.packet.sampleSmth / 255);
      c.fillStyle = "#cff6ec"; c.beginPath(); c.arc(cursorX, y, 3.2, 0, TAU); c.fill();
    }
  }

  function updateMetrics(frame) {
    const f = frame ? frame.features : null;
    text("accelMetric", f ? f.linear_accel_magnitude_g.toFixed(3) : "—");
    text("spinMetric", f ? f.angular_speed_dps.toFixed(1) : "—");
    text("tiltMetric", f && f.kinetic_valid ? f.roll_deg.toFixed(1) + "° / " + f.pitch_deg.toFixed(1) + "°" : f ? "Legacy axes" : "—");
    const qualified = f && f.oscillation_confidence > 0.1;
    text("cadenceMetric", qualified ? f.oscillation_hz.toFixed(2) + " Hz" : "—");
    text("cadenceConfidence", f && f.kinetic_valid ? "Confidence " + Math.round(f.oscillation_confidence * 100) + "%" : "Not available in the legacy extractor");
    // The cursor continues through gaps; a held historical packet must not
    // freeze gesture recency or imply that a new peak was generated.
    const age = f && f.gesture_timestamp_us
      ? state.time - (f.gesture_timestamp_us - state.run.meta.origin_timestamp_us) / 1e6 : Infinity;
    const activeGesture = f && f.gesture !== "none" && age >= 0 && age < 0.7;
    text("gestureTag", activeGesture ? f.gesture.toUpperCase() : f && f.still ? "STILL" : "NO RECENT GESTURE");
    $("gestureTag").classList.toggle("active", !!activeGesture);
    const fresh = frameIsCurrent(frame);
    text("peakTag", (frame && !fresh ? "LAST PEAK " : "PEAK ") + (frame ? frame.packet.samplePeak : 0));
    $("peakTag").classList.toggle("active", fresh && frame.packet.samplePeak === 1);
    text("transportTag", fresh ? frame.emission_eligible ? "ELIGIBLE · NOT SENT" : "MODELLED SEND SUPPRESSED" : "NO CURRENT FRAME");
    $("transportTag").classList.toggle("on", !!fresh && frame.emission_eligible);
    $("copyHex").disabled = !frame || state.pending || state.recording;
    $("scrub").value = String(state.time);
    text("timeReadout", state.time.toFixed(2) + " / " + duration().toFixed(2) + " s");
  }

  function setupPacketPanel() {
    for (const [offset, length, name] of packetFields) {
      const row = document.createElement("tr");
      row.tabIndex = 0; row.dataset.start = offset; row.dataset.length = length;
      for (const value of [length === 1 ? String(offset) : offset + "–" + (offset + length - 1), name, "—"]) {
        const cell = document.createElement("td"); cell.textContent = value; row.append(cell);
      }
      row.addEventListener("mouseenter", () => highlightBytes(offset, length));
      row.addEventListener("focus", () => highlightBytes(offset, length));
      row.addEventListener("mouseleave", () => highlightBytes(-1, 0));
      row.addEventListener("blur", () => highlightBytes(-1, 0));
      $("packetRows").append(row);
    }
    for (let i = 0; i < 44; i++) {
      const node = document.createElement("span");
      node.className = "byte" + ([6, 7, 17, 34, 35].includes(i) ? " reserved" : "");
      node.dataset.offset = String(i); node.textContent = "—";
      $("byteGrid").append(node);
    }
  }

  function highlightBytes(start, length) {
    [...$("byteGrid").children].forEach((node, i) => node.classList.toggle("selected", i >= start && i < start + length));
  }

  function updatePacket(frame) {
    const key = frame ? state.run.packet_sha256 + ":" + frame.index : "none";
    if (key === state.packetKey) return;
    state.packetKey = key;
    [...$("packetRows").children].forEach((row, index) => {
      row.children[2].textContent = frame ? packetFields[index][3](frame.packet) : "—";
    });
    [...$("byteGrid").children].forEach((node, i) => {
      const hex = frame ? frame.packet.hex.slice(i * 2, i * 2 + 2) : "—";
      node.textContent = hex; node.title = "Byte " + i + ": " + hex;
    });
    text("hexValue", frame ? frame.packet.hex : "No generated packet at this point in the trace.");
    text("frameIndex", frame ? "FRAME " + frame.index : "FRAME —");
    text("packetCaption", frame
      ? "Audio Sync V2 · 44 bytes · t=" + (frame.t_us / 1e6).toFixed(6) + " s · decoded from the bytes"
      : "Audio Sync V2 · 44 bytes · little-endian binary32");
  }

  function updateSummary() {
    const s = state.run.summary;
    $("runSummary").replaceChildren();
    const entries = [
      ["Generated", s.generated_frames], ["Eligible in model", s.eligible_frames],
      ["Actually sent", 0], ["Peak frames", s.peak_frames],
      ["Minimum spacing", s.minimum_frame_interval_us ? (s.minimum_frame_interval_us / 1000).toFixed(2) + " ms" : "—"],
    ];
    for (const [name, value] of entries) {
      const span = document.createElement("span");
      span.append(document.createTextNode(name + " "));
      const strong = document.createElement("strong"); strong.textContent = String(value);
      span.append(strong); $("runSummary").append(span);
    }
    text("timelineCaption", state.run.meta.profile_name + " · " + s.generated_frames + " generated frames · fresh processing state");
  }

  function updateEvidence() {
    const run = state.run;
    const entries = [
      ["Trace title", run.trace_title],
      ["Source provenance", run.source.kind + ": " + (run.source.description || "No description supplied")],
      ["Trace SHA-256 (exact CSV bytes)", run.trace_sha256],
      ["Native engine SHA-256", run.engine_sha256],
      ["Generated packet stream SHA-256", run.packet_sha256],
      ["Protocol / profile", run.meta.protocol + " / " + run.meta.profile_name],
      ["Calibration mode", run.meta.config.calibration],
      ["Final calibration parameters", JSON.stringify(run.summary.final_calibration)],
    ];
    const dl = document.createElement("dl");
    for (const [key, value] of entries) {
      const term = document.createElement("dt"); term.textContent = key;
      const definition = document.createElement("dd"); definition.textContent = value;
      dl.append(term, definition);
    }
    $("provenance").replaceChildren(dl);
    const log = $("eventLog"); log.replaceChildren();
    for (const event of run.events.slice(0, 160)) {
      const item = document.createElement("li"), time = document.createElement("time");
      time.textContent = (event.t_us / 1e6).toFixed(3) + " s";
      item.append(time, document.createTextNode(event.event + " · " + (event.state || event.name || "observed in replay")));
      log.append(item);
    }
    if (run.events.length > 160) {
      const item = document.createElement("li"); item.textContent = "Additional events are included in exported replay evidence."; log.append(item);
    }
  }

  async function compareProfiles() {
    if (!state.renderedTrace || state.busy || state.pending || state.recording) return;
    state.busy = true; controlsReady();
    const revision = state.revision;
    notice("Comparing all five instruments against the same sensor samples…");
    try {
      const result = await api("/api/compare", { trace: state.renderedTrace, config: config(), network: network() });
      if (revision !== state.revision) return;
      state.comparison = result.runs;
      $("comparisonPanel").hidden = false;
      const rows = $("comparisonRows"); rows.replaceChildren();
      for (const run of result.runs) {
        const slug = run.meta.config.profile;
        const row = document.createElement("tr"), first = document.createElement("td");
        const dot = document.createElement("span"); dot.className = "comparison-dot"; dot.style.backgroundColor = profiles[slug].color;
        first.append(dot, document.createTextNode(run.meta.profile_name)); row.append(first);
        for (const value of [run.summary.peak_frames, run.summary.mean_smoothed.toFixed(2), run.summary.maximum_smoothed.toFixed(2), run.summary.generated_frames]) {
          const cell = document.createElement("td"); cell.textContent = String(value); row.append(cell);
        }
        const cell = document.createElement("td"), button = document.createElement("button");
        button.className = "button secondary"; button.textContent = "Inspect"; button.addEventListener("click", () => applyProfile(slug));
        cell.append(button); row.append(cell); rows.append(row);
      }
      drawComparison();
      notice("Comparison ready. All curves share the same trace and selected calibration policy.", "ok");
    } catch (error) { notice(error.message, "error"); }
    finally {
      state.busy = false; controlsReady();
      if (state.needsReplay) { state.needsReplay = false; replayTrace(state.recording); }
    }
  }

  function drawComparison() {
    if (!state.comparison || $("comparisonPanel").hidden) return;
    const { context: c, width: w, height: h } = canvasContext($("comparisonPlot"));
    const left = 44, top = 20, cw = w - 65, ch = h - 45;
    c.font = "8px ui-monospace,Consolas,monospace";
    for (const value of [0, 128, 255]) {
      const y = top + ch * (1 - value / 255);
      c.strokeStyle = "#263e4e"; c.beginPath(); c.moveTo(left, y); c.lineTo(w - 21, y); c.stroke();
      c.fillStyle = "#638399"; c.textAlign = "right"; c.fillText(String(value), left - 8, y + 3);
    }
    for (const run of state.comparison) {
      plotLine(c, run.frames, run.summary.duration_us, "sampleSmth", profiles[run.meta.config.profile].color, left, top, cw, ch, 0.9, run.summary.packet_period_us * (run.comparison_stride || 1));
    }
  }

  function download(name, data, type) {
    const blob = data instanceof Blob ? data : new Blob([data], { type });
    const link = document.createElement("a"), url = URL.createObjectURL(blob);
    link.href = url; link.download = name; document.body.append(link); link.click(); link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }
  function jsonDownload(name, object) { download(name, JSON.stringify(object, null, 2) + "\n", "application/json"); }
  function fileStem() { return "kinetic-" + state.run.meta.config.profile + "-" + state.run.trace_sha256.slice(0, 10); }

  async function importFile(file) {
    if (!file) return;
    if (file.size > 4 * 1024 * 1024) { notice("Import is limited to 4 MiB.", "error"); return; }
    try {
      const raw = await file.text();
      let trace, settings = null;
      if (raw.trimStart().startsWith("{")) {
        const parsed = JSON.parse(raw);
        if (parsed.schema === "wledimuudp.kinetic-experiment.v1") {
          trace = parsed.trace; settings = parsed;
        } else { trace = parsed; }
        if (!trace || trace.schema !== "wledimuudp.imu-trace.v1") throw new Error("Unsupported trace schema.");
      } else {
        trace = {
          schema: "wledimuudp.imu-trace.v1", title: file.name.slice(0, 150),
          source: { kind: "unknown", description: "Imported raw CSV. Capture provenance has not been asserted." }, csv: raw,
        };
      }
      if (settings) {
        const cfg = settings.config || {};
        if (cfg.profile in profiles) applyProfile(cfg.profile, false);
        for (const [key, id] of [["sensitivity", "sensitivity"], ["gain", "gain"], ["response", "response"], ["spectral_motion", "spectralMotion"], ["rate_hz", "rate"]]) {
          if (typeof cfg[key] === "number" && Number.isFinite(cfg[key])) $(id).value = String(cfg[key]);
        }
        if (["auto", "startup", "reference"].includes(cfg.calibration)) $("calibration").value = cfg.calibration;
        const model = settings.network || {};
        if (Number.isFinite(model.outage_start_s) && Number.isFinite(model.outage_end_s)) {
          $("outageEnabled").checked = model.outage_end_s > 0;
          // A disabled experiment encodes 0,0. Preserve a usable editable
          // interval so turning the model on later does not remain disabled.
          if (model.outage_end_s > 0) {
            $("outageStart").value = String(model.outage_start_s);
            $("outageEnd").value = String(model.outage_end_s);
          }
          updateOutageControls();
        }
        updateReadouts();
      }
      state.trace = trace; state.playing = false; state.time = 0; text("play", "Play");
      state.comparison = null; $("comparisonPanel").hidden = true;
      scheduleReplay();
    } catch (error) { notice("Import failed: " + error.message, "error"); }
  }

  function updateOutageControls() {
    $("outageStart").disabled = !$("outageEnabled").checked;
    $("outageEnd").disabled = !$("outageEnabled").checked;
  }

  function drawPad() {
    if (!$("padPanel").open) return;
    const { context: c, width: w, height: h } = canvasContext($("motionPad"));
    c.fillStyle = "#0b1722"; c.fillRect(0, 0, w, h);
    c.strokeStyle = "#294757"; c.lineWidth = 1;
    for (let i = 1; i < 6; i++) {
      c.beginPath(); c.moveTo(w * i / 6, 12); c.lineTo(w * i / 6, h - 12); c.stroke();
      c.beginPath(); c.moveTo(12, h * i / 6); c.lineTo(w - 12, h * i / 6); c.stroke();
    }
    c.strokeStyle = "#4d7888"; c.beginPath(); c.ellipse(w / 2, h / 2, w * 0.33, h * 0.33, 0, 0, TAU); c.stroke();
    const x = (state.pad.targetX + 1) / 2 * (w - 40) + 20;
    const y = (state.pad.targetY + 1) / 2 * (h - 40) + 20;
    c.fillStyle = state.recording ? "#f5b080" : "#71e0cd"; c.shadowColor = c.fillStyle; c.shadowBlur = 17;
    c.beginPath(); c.arc(x, y, 7, 0, TAU); c.fill(); c.shadowBlur = 0;
    c.fillStyle = "#789bb2"; c.font = "9px ui-monospace,Consolas,monospace";
    c.textAlign = "left"; c.fillText("PITCH / ROLL · SYNTHETIC", 12, 18);
    c.textAlign = "right"; c.fillText(state.pad.spin ? "SPIN ON" : "TILT PAD", w - 12, h - 11);
  }

  function startRecording() {
    if (state.recording) { stopRecording(); return; }
    if (!state.info) return;
    state.playing = false; text("play", "Play"); state.recording = true;
    state.recordStart = performance.now(); state.lastLiveRequest = 0; state.nextPadSample = 400;
    state.pad.roll = 0; state.pad.pitch = 0; state.pad.strikes = []; state.pad.spin = false;
    state.recordRows = [state.info.csv_header];
    for (let i = 0; i < 400; i++) state.recordRows.push((i * 5000) + ",0,0,1,0,0,0,1");
    state.comparison = null; $("comparisonPanel").hidden = true;
    ++state.revision; state.pending = true;
    $("record").classList.add("recording"); text("record", "Stop & replay");
    $("strike").disabled = false; $("spinPad").disabled = false; $("spinPad").setAttribute("aria-pressed", "false");
    document.body.classList.add("recording"); controlsReady();
    notice("Recording pointer-authored synthetic IMU input. Press Space for an impact.", "ok");
  }

  function padTrace() {
    return {
      schema: "wledimuudp.imu-trace.v1", title: "Recorded gesture pad",
      source: {
        kind: "synthetic", generator: "gesture-pad-v1", sample_period_us: 5000,
        description: "Pointer-authored tilt, optional gravity-axis spin and explicit impact pulses. Includes 2 s synthetic stillness.",
        note: "Not a physical sensor capture; native filters start fresh.",
        units: { accel: "g", gyro: "deg/s", timestamp: "us" },
      },
      csv: state.recordRows.join("\n") + "\n",
    };
  }

  function stopRecording() {
    if (!state.recording) return;
    state.recording = false; state.trace = padTrace();
    $("record").classList.remove("recording"); text("record", "Record gesture");
    $("strike").disabled = true; $("spinPad").disabled = true; document.body.classList.remove("recording");
    text("recordStatus", (state.nextPadSample / 200 - 2).toFixed(2) + " s recorded plus the 2 s synthetic calibration lead-in.");
    state.time = Math.max(0, (state.nextPadSample - 1) / 200);
    ++state.revision; state.pending = true;
    replayTrace();
  }

  function samplePad(index) {
    // This is kinematic stimulus authoring, not motion-analysis/mapping DSP.
    // Orientation rate is bounded; gyro follows the same authored rotation.
    const dt = 0.005;
    const targetRoll = state.pad.targetX * 55 * Math.PI / 180;
    const targetPitch = -state.pad.targetY * 40 * Math.PI / 180;
    const clamp = (v, low, high) => Math.max(low, Math.min(high, v));
    const rd = clamp((targetRoll - state.pad.roll) / dt, -Math.PI, Math.PI);
    const pd = clamp((targetPitch - state.pad.pitch) / dt, -Math.PI, Math.PI);
    state.pad.roll += rd * dt; state.pad.pitch += pd * dt;
    const r = state.pad.roll, p = state.pad.pitch;
    const gravity = [-Math.sin(p), Math.sin(r) * Math.cos(p), Math.cos(r) * Math.cos(p)];
    const gyro = [rd, pd * Math.cos(r), -pd * Math.sin(r)].map(v => v * 180 / Math.PI);
    if (state.pad.spin) for (let axis = 0; axis < 3; axis++) gyro[axis] += gravity[axis] * 150;
    const time = index * dt;
    let impact = 0;
    for (const at of state.pad.strikes) {
      const elapsed = time - at;
      if (elapsed >= 0 && elapsed < 0.12) impact += 1.25 * Math.exp(-elapsed / 0.025);
    }
    state.pad.strikes = state.pad.strikes.filter(at => time - at < 0.2);
    const accel = [...gravity]; accel[2] += Math.min(impact, 2.5);
    state.recordRows.push((index * 5000) + "," + [...accel, ...gyro].map(v => v.toFixed(6)).join(",") + ",1");
  }

  function advanceRecording(now) {
    if (!state.recording) return;
    const elapsed = Math.min(30, (now - state.recordStart) / 1000);
    const target = 400 + Math.floor(elapsed * 200);
    // A suspended/slow tab preserves a visible timestamp gap, not an invented
    // backlog of evenly observed pointer samples.
    if (target - state.nextPadSample > 40) state.nextPadSample = target - 40;
    while (state.nextPadSample <= target) samplePad(state.nextPadSample++);
    text("recordStatus", elapsed.toFixed(1) + " / 30.0 s · synthetic sensor recording");
    if (elapsed >= 30) { stopRecording(); return; }
    if (now - state.lastLiveRequest > 550 && !state.busy) {
      state.lastLiveRequest = now; state.trace = padTrace(); replayTrace(true);
    }
  }

  function strike() {
    if (!state.recording) return;
    state.pad.strikes.push(state.nextPadSample / 200);
  }

  function seek(seconds) {
    state.time = Math.max(0, Math.min(duration(), seconds));
    state.dirty = true;
  }

  function draw() {
    const frame = frameAt(state.time);
    drawLights(frame); drawSpectrum(frame); drawTimeline(); updateMetrics(frame); updatePacket(frame); drawPad();
  }

  function animate(now) {
    const dt = state.lastAnimation ? Math.min(0.2, (now - state.lastAnimation) / 1000) : 0;
    state.lastAnimation = now;
    advanceRecording(now);
    if (state.playing && state.run && !state.recording) {
      state.time += dt * state.speed;
      if (state.time > duration()) {
        if (state.looping) state.time = 0;
        else { state.time = duration(); state.playing = false; text("play", "Play"); }
      }
    }
    if (state.dirty || state.playing || state.recording) {
      draw(); state.dirty = false;
    }
    requestAnimationFrame(animate);
  }

  function wireUi() {
    setupPacketPanel();
    for (const [slug, definition] of Object.entries(profiles)) {
      const button = document.createElement("button"); button.className = "profile-button";
      button.dataset.profile = slug; button.setAttribute("aria-pressed", String(slug === state.profile));
      button.style.setProperty("--profile-color", definition.color);
      const symbol = document.createElement("span"); symbol.className = "profile-symbol"; symbol.setAttribute("aria-hidden", "true"); symbol.textContent = definition.symbol;
      const copy = document.createElement("span"), title = document.createElement("strong"), sub = document.createElement("small");
      title.textContent = definition.short; sub.textContent = definition.sub; copy.append(title, sub); button.append(symbol, copy);
      button.addEventListener("click", () => applyProfile(slug)); $("profileButtons").append(button);
    }
    applyProfile(state.profile, false);
    for (const id of ["sensitivity", "gain", "response", "spectralMotion"]) {
      $(id).addEventListener("input", () => { updateReadouts(); scheduleReplay(); });
    }
    for (const id of ["calibration", "rate", "outageStart", "outageEnd"]) $(id).addEventListener("change", scheduleReplay);
    $("outageEnabled").addEventListener("change", () => { updateOutageControls(); scheduleReplay(); });
    $("score").addEventListener("change", () => {
      const score = state.info.scores.find(item => item.id === $("score").value);
      text("scoreNote", score ? score.description : "");
    });
    $("generate").addEventListener("click", loadScore);
    $("importTrace").addEventListener("click", () => $("traceFile").click());
    $("traceFile").addEventListener("change", () => { importFile($("traceFile").files[0]); $("traceFile").value = ""; });
    $("play").addEventListener("click", () => {
      if (!state.run) return;
      if (state.time >= duration()) state.time = 0;
      state.playing = !state.playing; text("play", state.playing ? "Pause" : "Play"); state.dirty = true;
    });
    $("rewind").addEventListener("click", () => seek(0));
    $("scrub").addEventListener("input", () => seek(Number($("scrub").value)));
    $("speed").addEventListener("change", () => { state.speed = Number($("speed").value); });
    $("loop").addEventListener("click", () => { state.looping = !state.looping; $("loop").setAttribute("aria-pressed", String(state.looping)); });
    $("timeline").addEventListener("pointerdown", (event) => {
      const box = $("timeline").getBoundingClientRect();
      seek((event.clientX - box.left - 44) / (box.width - 64) * duration());
    });
    $("timeline").addEventListener("keydown", event => {
      if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
        event.preventDefault(); seek(state.time + (event.key === "ArrowRight" ? 0.1 : -0.1));
      }
    });
    for (const button of document.querySelectorAll("[data-view]")) {
      button.addEventListener("click", () => {
        state.view = button.dataset.view;
        for (const sibling of document.querySelectorAll("[data-view]")) sibling.setAttribute("aria-pressed", String(sibling === button));
        state.dirty = true;
      });
    }
    $("compare").addEventListener("click", compareProfiles);
    $("closeComparison").addEventListener("click", () => { $("comparisonPanel").hidden = true; });
    $("exportExperiment").addEventListener("click", () => {
      if (!state.run || !state.renderedTrace || state.pending) return;
      jsonDownload(fileStem() + ".experiment.json", {
        schema: "wledimuudp.kinetic-experiment.v1", trace: state.renderedTrace,
        config: state.run.requested_config, network: state.run.network,
        evidence: { engine_sha256: state.run.engine_sha256, trace_sha256: state.run.trace_sha256, packet_sha256: state.run.packet_sha256 },
        note: "Fresh native replay; synthetic control spectra, no microphone audio or physical lighting claim.",
      });
    });
    $("exportTrace").addEventListener("click", () => { if (state.renderedTrace && !state.pending) jsonDownload(fileStem() + ".trace.json", state.renderedTrace); });
    $("exportFirmware").addEventListener("click", () => {
      if (!state.run || state.pending) return;
      const cfg = state.run.requested_config;
      const number = value => Number(value).toFixed(6) + "F";
      const header = [
        "#pragma once",
        "",
        "// Kinetic Lab settings for the evaluated " + state.run.meta.config.profile + " profile.",
        "// Copy to config/instrument.local.hpp and rebuild the chosen PlatformIO profile.",
        "// Boot profile is selected by the build environment; serial keys 1..5 also select it.",
        "// Balanced-v1 preserves its original constants and ignores these four controls.",
        "// This file contains no credentials. It does not install or flash firmware.",
        "namespace wledimuudp::instrument_settings {",
        "inline constexpr float kSensitivity = " + number(cfg.sensitivity) + ";",
        "inline constexpr float kOutputGain = " + number(cfg.gain) + ";",
        "inline constexpr float kResponse = " + number(cfg.response) + ";",
        "inline constexpr float kSpectralMotion = " + number(cfg.spectral_motion) + ";",
        "} // namespace wledimuudp::instrument_settings",
        "",
      ].join("\n");
      download("instrument.local.hpp", header, "text/plain");
      notice("Saved instrument.local.hpp. Copy it into config/ and rebuild your chosen profile; no install or flashing was performed.", "ok");
    });
    $("exportReplay").addEventListener("click", () => { if (state.run && !state.pending) jsonDownload(fileStem() + ".replay.json", state.run); });
    $("exportPackets").addEventListener("click", () => {
      if (!state.run || state.pending) return;
      const bytes = new Uint8Array(state.run.frames.length * 44);
      state.run.frames.forEach((frame, index) => {
        for (let i = 0; i < 44; i++) bytes[index * 44 + i] = parseInt(frame.packet.hex.slice(i * 2, i * 2 + 2), 16);
      });
      download(fileStem() + ".generated.bin", bytes, "application/octet-stream");
      notice("Saved generated 44-byte packets. Timing, provenance and simulated suppression are in Save replay evidence.", "ok");
    });
    $("copyHex").addEventListener("click", async () => {
      const frame = frameAt(state.time); if (!frame) return;
      try { await navigator.clipboard.writeText(frame.packet.hex); notice("Copied the exact 44-byte generated packet as hexadecimal.", "ok"); }
      catch (_) { notice("Clipboard access was denied. Select the displayed hex string to copy it manually.", "error"); }
    });
    $("padPanel").addEventListener("toggle", () => { state.dirty = true; });
    $("record").addEventListener("click", startRecording);
    $("strike").addEventListener("click", strike);
    $("spinPad").addEventListener("click", () => { state.pad.spin = !state.pad.spin; $("spinPad").setAttribute("aria-pressed", String(state.pad.spin)); state.dirty = true; });
    function pointPad(event) {
      const box = $("motionPad").getBoundingClientRect();
      state.pad.targetX = Math.max(-1, Math.min(1, (event.clientX - box.left - 20) / (box.width - 40) * 2 - 1));
      state.pad.targetY = Math.max(-1, Math.min(1, (event.clientY - box.top - 20) / (box.height - 40) * 2 - 1));
      state.dirty = true;
    }
    $("motionPad").addEventListener("pointermove", pointPad);
    $("motionPad").addEventListener("pointerdown", event => { $("motionPad").setPointerCapture(event.pointerId); $("motionPad").focus(); pointPad(event); });
    $("motionPad").addEventListener("keydown", event => {
      if (event.key.startsWith("Arrow")) {
        event.preventDefault();
        const delta = 0.08;
        if (event.key === "ArrowLeft") state.pad.targetX -= delta;
        if (event.key === "ArrowRight") state.pad.targetX += delta;
        if (event.key === "ArrowUp") state.pad.targetY -= delta;
        if (event.key === "ArrowDown") state.pad.targetY += delta;
        state.pad.targetX = Math.max(-1, Math.min(1, state.pad.targetX));
        state.pad.targetY = Math.max(-1, Math.min(1, state.pad.targetY));
        state.dirty = true;
      }
    });
    document.addEventListener("keydown", event => {
      if (event.code === "Space" && state.recording && !["INPUT", "SELECT", "TEXTAREA", "BUTTON"].includes(document.activeElement.tagName)) {
        event.preventDefault(); if (!event.repeat) strike();
      }
    });
    document.addEventListener("visibilitychange", () => {
      if (document.hidden) {
        state.playing = false; text("play", "Play");
        if (state.recording) stopRecording();
      }
    });
    window.addEventListener("resize", () => { state.dirty = true; drawComparison(); });
  }

  async function start() {
    wireUi(); requestAnimationFrame(animate);
    try {
      state.info = await api("/api/info");
      if (state.info.network_emission !== false || state.info.engine.schema !== "wledimuudp.kinetic-replay.v1") {
        throw new Error("The native evaluator did not return the required offline schema.");
      }
      for (const score of state.info.scores) {
        const option = document.createElement("option"); option.value = score.id; option.textContent = score.name; $("score").append(option);
      }
      $("score").value = "showcase";
      text("scoreNote", state.info.scores.find(item => item.id === "showcase").description);
      text("engineBadge", "C++ engine connected · " + state.info.engine_sha256.slice(0, 12));
      controlsReady(); await loadScore();
    } catch (error) {
      text("engineBadge", "Native engine unavailable"); notice(error.message, "error");
    }
  }

  start();
})();
