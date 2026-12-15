import {
  CONSTANTS, STATE, STATE_NAMES, EVT, PulseMedSupervisor, decodeFaults, formatHex32,
} from "./lib/pulsemed-twin.mjs";

const el = (id) => document.getElementById(id);
const faultButtons = [...document.querySelectorAll("[data-fault]")];
const tabs = [...document.querySelectorAll("[role=tab]")];
const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)");
const sup = new PulseMedSupervisor(1000);
const activeInjections = new Set();
const { TICK_PERIOD_US, RECOVERY_CLEAN_TICKS, BLACKBOX_CAPACITY } = CONSTANTS;
const tickMs = TICK_PERIOD_US / 1000;
const historySize = 2000 / tickMs + 1;
const samples = new Array(historySize);
let running = true;
let previousTime = null;
let playbackId;
let frame;

function setText(node, text) {
  if (node.textContent !== text) node.textContent = text;
}

// CSS and the simulation work independently of both optional CDN resources.
function enhance() {
  if (!navigator.onLine) return;
  const fonts = document.createElement("link");
  fonts.rel = "stylesheet";
  fonts.href = "https://fonts.googleapis.com/css2?family=IBM+Plex+Sans:wght@400;500;600;700&family=JetBrains+Mono:wght@400;500;600&display=swap";
  fonts.onload = () => document.fonts.ready.then(drawScopes);
  document.head.append(fonts);

  const script = document.createElement("script");
  script.async = true;
  script.src = "https://cdnjs.cloudflare.com/ajax/libs/gsap/3.12.5/gsap.min.js";
  script.onload = () => animate(".monitor, .supervisor, .deck", { y: 5, stagger: 0.045 });
  document.head.append(script);
}

function animate(target, options) {
  if (!reducedMotion.matches && window.gsap) {
    window.gsap.from(target, {
      duration: 0.28, ease: "power2.out", clearProps: "transform", overwrite: "auto", ...options,
    });
  }
}

function nextTimestamp() {
  return 2000 + sup.tick_count * TICK_PERIOD_US;
}

function buildFrame() {
  // Stretch the demo wave period for the two-second sweep. The twin still gets 1 ms frames.
  const phase = sup.tick_count * 0.014;
  const baseF = Math.round(4200 + Math.sin(phase) * 1800);
  const baseQ = Math.round(25000 + Math.cos(phase * 0.5) * 2400);
  const input = {
    timestamp_us: nextTimestamp(),
    loop_exec_us: 38 + (sup.tick_count % 7),
    force_mn: [baseF + 18, baseF - 14, baseF + 6],
    flow_ulh: [baseQ + 90, baseQ - 70, baseQ + 20],
    pressure_pa: 18500 + Math.round(Math.sin(phase * 0.7) * 1400),
    bubble_ul: 0,
    hw_estop_asserted: 0,
  };
  if (activeInjections.has("force_ch2")) input.force_mn[2] = baseF + 4200;
  if (activeInjections.has("flow_ch0")) input.flow_ulh[0] = 0;
  if (activeInjections.has("dual_force")) input.force_mn = [1400, 5200, 9800];
  if (activeInjections.has("occlusion")) input.pressure_pa = 72000;
  if (activeInjections.has("bubble")) input.bubble_ul = 65;
  if (activeInjections.has("wcet")) input.loop_exec_us = 295;
  if (activeInjections.has("estop")) input.hw_estop_asserted = 1;
  return input;
}

function advance(count = 1) {
  for (let i = 0; i < count; i++) {
    frame = buildFrame();
    const cmd = sup.step(frame);
    samples[(sup.tick_count - 1) % historySize] = [
      ...frame.force_mn, cmd.cmd_force_mn, cmd.cmd_flow_ulh, frame.pressure_pa,
    ];
  }
  render();
}

function playback(now) {
  if (!running) return;
  // Keep fractional milliseconds between paints. Never replay a background tab's backlog.
  if (previousTime === null) previousTime = now;
  const elapsed = Math.min(100, now - previousTime);
  const ticks = Math.floor(elapsed / tickMs);
  if (ticks > 0) {
    previousTime = now - (elapsed - ticks * tickMs);
    advance(ticks);
  }
  playbackId = requestAnimationFrame(playback);
}

function setRunning(on) {
  if (running === on) return;
  running = on;
  previousTime = null;
  el("btn-toggle").querySelector("span").textContent = on ? "Pause" : "Resume";
  el("btn-toggle").querySelector("use").setAttribute("href", on ? "#pause" : "#play");
  el("playback").classList.toggle("paused", !on);
  el("playback-text").textContent = on ? "LIVE" : "PAUSED";
  if (on) {
    playbackId = requestAnimationFrame(playback);
  } else {
    cancelAnimationFrame(playbackId);
    render();
  }
}

const channels = ["F0", "F1", "F2", "Q0", "Q1", "Q2"].map((name) => {
  const node = el("led-" + name.toLowerCase());
  const value = document.createElement("strong");
  const units = document.createElement("small");
  units.textContent = name.startsWith("F") ? "N" : "mL/h";
  node.append(name, value, units);
  return { name, node, value, units };
});

function updateVoter(offset, inputs, mask) {
  inputs.forEach((sample, index) => {
    const { node, name, value, units } = channels[offset + index];
    const healthy = (mask & (1 << index)) !== 0;
    const health = healthy ? "Healthy" : mask ? "Isolated" : "No agreement";
    const reading = (sample / 1000).toFixed(3);
    node.classList.toggle("isolated", !healthy && mask !== 0);
    node.classList.toggle("failed", !mask);
    setText(value, reading);
    node.title = name + " · " + health + " · " + reading + " " + units.textContent;
    node.setAttribute("aria-label", node.title);
  });
}

function gauge(id, output, value, limit, unit, alarm) {
  const node = el(id);
  node.classList.toggle("alarm", alarm);
  node.style.setProperty("--level", Math.min(100, value / limit * 100) + "%");
  setText(el(output), value + " / " + limit + " " + unit);
}

function renderSupervisor() {
  const cmd = sup.last_cmd;
  const tripped = Boolean(cmd.clamp_engaged);
  const degraded = sup.state === STATE.DEGRADED_TMR;
  const severity = tripped ? " alarm" : degraded ? " degraded" : "";
  el("state-pill").className = "badge" + severity;
  setText(el("state-text"), sup.stateName());
  el("clamp-pill").classList.toggle("closed", tripped);
  el("valve-pill").classList.toggle("closed", Boolean(cmd.valve_closed));
  setText(el("clamp-state"), tripped ? "Engaged" : "Open");
  setText(el("valve-state"), cmd.valve_closed ? "Closed" : "Open");

  const { WCET_BUDGET_US, BUBBLE_LIMIT_UL } = CONSTANTS;
  gauge("loop", "val-wcet", frame.loop_exec_us, WCET_BUDGET_US, "µs", frame.loop_exec_us > WCET_BUDGET_US);
  gauge("air", "val-air", frame.bubble_ul, BUBBLE_LIMIT_UL, "µL", frame.bubble_ul >= BUBBLE_LIMIT_UL);
  const clean = sup.consecutive_clean_ticks;
  const ready = tripped && !sup.active_faults && clean >= RECOVERY_CLEAN_TICKS;
  const faults = decodeFaults(sup.active_faults);
  let message = "All 6 TMR channels healthy";
  if (faults.length) {
    const isolated = channels.filter((_, i) => {
      const mask = i < 3 ? cmd.force_healthy_mask : cmd.flow_healthy_mask;
      return mask && !(mask & (1 << (i % 3)));
    });
    message = tripped ? "Outputs zeroed · " + faults.join(" · ")
      : isolated.map(({ name }) => name).join(" + ") + " isolated · Voting on healthy channels";
  } else if (tripped) {
    message = ready ? "Outputs locked · Confirm recovery below" : "Outputs locked · Waiting for clean ticks";
  } else if (degraded) {
    message = "Inputs clear · Waiting for clean ticks";
  }
  el("fault-banner").className = severity.trim();
  setText(el("fault-summary"), message);
  el("btn-ack").disabled = !ready;
  setText(el("clean-ticks"), tripped && sup.active_faults
    ? "Clear all faults to start the 5 clean ticks."
    : "Clean ticks " + clean.toLocaleString("en-US") + " · " + RECOVERY_CLEAN_TICKS + " required for recovery");
}

let lastReadout = 0;
function render() {
  // Hold digits briefly so the 1 kHz samples remain legible between screen refreshes.
  const now = performance.now();
  if (now - lastReadout >= 100 || !running || previousTime === null || sup.bb_write_seq !== verifiedSeq) {
    lastReadout = now;
    setText(el("tick-count"), String(sup.tick_count).padStart(6, "0"));
    setText(el("val-force"), (sup.last_cmd.cmd_force_mn / 1000).toFixed(2));
    setText(el("val-flow"), (sup.last_cmd.cmd_flow_ulh / 1000).toFixed(1));
    setText(el("val-press"), (frame.pressure_pa / 1000).toFixed(1));
    updateVoter(0, frame.force_mn, sup.force_healthy_mask);
    updateVoter(3, frame.flow_ulh, sup.flow_healthy_mask);
    renderSupervisor();
  }
  if (verifiedSeq !== sup.bb_write_seq) verifyRing();
  drawScopes();
}

// The ring of plot samples is separate from the supervisor's forensic records.
// Values stay in integer mN, µL/h, and Pa until mapped to CSS pixels.
const monitors = [
  {
    canvas: el("canvas-force"), max: 16.5, step: 3, limit: CONSTANTS.FORCE_LIMIT_MN / 1000,
    label: "15 N LIMIT",
    signals: [
      { index: 0, color: "#7faff7" }, { index: 1, color: "#bdd7e4" },
      { index: 2, color: "#94d87e" }, { index: 3, color: "#3be5d1", primary: true },
    ],
  },
  {
    canvas: el("canvas-flow"), max: 85, step: 20, limit: CONSTANTS.PRESSURE_OCCLUSION_PA / 1000,
    label: "65 kPa OCCLUSION",
    signals: [
      { index: 4, color: "#5bc3ff", primary: true, scale: 2 },
      { index: 5, color: "#ffbc52", primary: true },
    ],
  },
];

// The three nominal inputs can differ by less than one pixel. Reorder the
// strokes on demand without applying any artificial offset to the readings.
const traceButtons = [...document.querySelectorAll("[data-trace]")];
function highlightTrace(channel) {
  for (const button of traceButtons) {
    button.setAttribute("aria-pressed", String(Number(button.dataset.trace) === channel));
  }
  monitors[0].highlight = channel;
}
for (const button of traceButtons) {
  button.addEventListener("click", () => {
    const index = Number(button.dataset.trace);
    highlightTrace(monitors[0].highlight === index ? null : index);
    drawScopes();
  });
}

function line(ctx, x, y, endX, endY, color, width = 1) {
  ctx.strokeStyle = color;
  ctx.lineWidth = width;
  ctx.beginPath();
  ctx.moveTo(x, y);
  ctx.lineTo(endX, endY);
  ctx.stroke();
}

function drawGrid(ctx, scope, plot) {
  const { left, right, top, bottom, width, height } = plot;
  const { max, step, limit, label } = scope;
  const dualAxis = scope.signals.length === 2;
  const dangerY = bottom - height * limit / max;
  const small = width < 450;
  ctx.font = (small ? "10" : "11") + 'px "JetBrains Mono", Consolas, monospace';
  ctx.textBaseline = "middle";
  for (let i = 0; i <= 40; i++) {
    const x = Math.round(left + width * i / 40) + 0.5;
    line(ctx, x, top, x, bottom, i % 5 ? "#0f202a" : "#1b303b");
    if (i % (small ? 10 : 5) === 0) {
      ctx.fillStyle = "#8299ab";
      ctx.textAlign = i === 40 ? "right" : i === 0 ? "left" : "center";
      ctx.fillText(i === 40 ? "0 ms" : String((i - 40) * 50), x, bottom + 16);
    }
  }
  for (let i = 0; i * step / 4 < max; i++) {
    const value = i * step / 4;
    const y = Math.round(bottom - height * value / max) + 0.5;
    line(ctx, left, y, right, y, i % 4 ? "#10212b" : "#203541");
    if (i % 4) continue;
    ctx.textAlign = "right";
    ctx.fillStyle = dualAxis ? "#80ccfb" : "#92aab9";
    ctx.fillText(value / (dualAxis ? 2 : 1), left - 9, y);
    if (dualAxis) {
      ctx.textAlign = "left";
      ctx.fillStyle = "#eab368";
      ctx.fillText(value, right + 9, y);
    }
  }

  ctx.fillStyle = "#f43f5e13";
  ctx.fillRect(left, top, width, dangerY - top);
  ctx.setLineDash([5, 5]);
  line(ctx, left, dangerY, right, dangerY, "#f43f5eaa");
  ctx.setLineDash([]);
  ctx.fillStyle = "#ff8da0";
  ctx.textAlign = "right";
  ctx.fillText(label, right - 7, dualAxis ? top + 8 : dangerY - 8);
}

function drawSignal(ctx, signal, plot, max) {
  const { right, bottom, width, height } = plot;
  const { color, index, primary, scale = 1 } = signal;
  const count = Math.min(sup.tick_count, historySize);
  const dx = width / (historySize - 1);
  const dy = height * scale / (max * 1000);
  const start = sup.tick_count - count;
  const firstX = right - dx * (count - 1);
  let y;
  ctx.beginPath();
  for (let i = 0; i < count; i++) {
    y = bottom - samples[(start + i) % historySize][index] * dy;
    ctx.lineTo(firstX + dx * i, y);
  }
  ctx.lineJoin = "round";
  if (primary) {
    ctx.strokeStyle = color + "25";
    ctx.lineWidth = 6;
    ctx.stroke();
  }
  ctx.strokeStyle = color;
  ctx.lineWidth = primary ? 2.2 : 1.45;
  ctx.stroke();
  if (primary) {
    const gradient = ctx.createLinearGradient(0, bottom - height, 0, bottom);
    gradient.addColorStop(0, color + "38");
    gradient.addColorStop(1, color + "03");
    ctx.lineTo(right, bottom);
    ctx.lineTo(firstX, bottom);
    ctx.fillStyle = gradient;
    ctx.fill();
  }
  ctx.beginPath();
  ctx.arc(right, y, primary ? 3.3 : 2, 0, Math.PI * 2);
  ctx.fillStyle = color;
  ctx.fill();
}

function drawScopes() {
  const dpr = window.devicePixelRatio || 1;
  for (const scope of monitors) {
    const { canvas } = scope;
    const { width: w, height: h } = canvas.getBoundingClientRect();
    if (!w || !h) continue;
    const pixelsX = Math.round(w * dpr);
    const pixelsY = Math.round(h * dpr);
    if (canvas.width !== pixelsX || canvas.height !== pixelsY) {
      canvas.width = pixelsX;
      canvas.height = pixelsY;
    }
    const ctx = canvas.getContext("2d");
    ctx.setTransform(pixelsX / w, 0, 0, pixelsY / h, 0, 0);
    ctx.clearRect(0, 0, w, h);
    const left = w < 500 ? 31 : 40;
    const right = w - (scope.signals.length === 2 ? left : 20);
    const bottom = h - 26;
    const top = 5;
    const plot = { left, right, top, bottom, width: right - left, height: bottom - top };
    drawGrid(ctx, scope, plot);
    line(ctx, right, top, right, bottom, "#527480");
    for (const signal of scope.signals) {
      if (signal.index !== scope.highlight) drawSignal(ctx, signal, plot, scope.max);
    }
    if (scope.highlight != null) {
      drawSignal(ctx, { ...scope.signals[scope.highlight], primary: true }, plot, scope.max);
    }
  }
}

// A null selection follows the newest record. An explicit selection stays pinned
// by sequence number, even when the backing array wraps to the same slot.
const pageSize = 6;
const eventLabels = {
  [EVT.BOOT]: "Boot", [EVT.STATE_CHANGE]: "State change", [EVT.TMR_ISOLATE]: "TMR isolation",
  [EVT.CLAMP_TRIP]: "Clamp trip", [EVT.RECOVERY_ACK]: "Recovery ACK", [EVT.CHECKPOINT]: "Checkpoint",
};
let selectedSeq = null;
let pageEnd = null;
let damagedSeq = null;
let verifiedSeq = -1;
let displayedFirst = 0;

const firstSeq = () => sup.bb_write_seq - sup.blackboxCount();
const lastSeq = () => sup.bb_write_seq - 1;
const entryAt = (seq) => sup.blackbox[seq % BLACKBOX_CAPACITY];
const transition = (entry) => STATE_NAMES[entry.prev_state] + " → " + STATE_NAMES[entry.next_state];

function verifyRing(forceRefresh = false) {
  verifiedSeq = sup.bb_write_seq;
  const result = sup.verifyBlackbox();
  if (damagedSeq !== null && damagedSeq < firstSeq()) {
    damagedSeq = null;
    forceRefresh = true;
  }
  if (selectedSeq !== null && selectedSeq < firstSeq()) {
    selectedSeq = null;
    pageEnd = null;
  }
  const badge = el("bb-pill");
  badge.classList.toggle("alarm", !result.ok);
  setText(badge, result.ok ? "✓ CRC-32C VERIFIED" : "CRC-32C TAMPER DETECTED");
  setText(el("bb-count"), sup.blackboxCount().toLocaleString("en-US") + " / 4,096 records");
  setText(el("bb-tail"), "Tail " + formatHex32(sup.bb_tail_crc32c));
  if (selectedSeq === null || forceRefresh || displayedFirst < firstSeq()) {
    renderRing();
  } else {
    el("newer").disabled = pageEnd === lastSeq();
    el("older").disabled = displayedFirst === firstSeq();
  }
}

function renderRing() {
  const newest = pageEnd ?? lastSeq();
  const oldest = Math.max(firstSeq(), newest - pageSize + 1);
  displayedFirst = oldest;
  const selected = selectedSeq ?? newest;
  const body = el("bb-tbody");
  const focused = document.activeElement;
  const focusSeq = body.contains(focused) ? Number(focused.dataset.seq) : null;
  const rows = document.createDocumentFragment();
  for (let seq = newest; seq >= oldest; seq--) {
    const entry = entryAt(seq);
    const row = document.createElement("tr");
    row.dataset.seq = seq;
    row.toggleAttribute("data-selected", seq === selected);
    row.toggleAttribute("data-damaged", seq === damagedSeq);
    const button = document.createElement("button");
    button.textContent = "#" + seq;
    button.dataset.seq = seq;
    button.setAttribute("aria-label", "Inspect record " + seq);
    button.setAttribute("aria-pressed", String(seq === selected));
    row.insertCell().append(button);
    row.insertCell().textContent = eventLabels[entry.event_kind];
    row.insertCell().textContent = transition(entry);
    row.insertCell().textContent = decodeFaults(entry.fault_mask).join(", ") || "None";
    row.insertCell().textContent = formatHex32(entry.chain_crc32c);
    rows.append(row);
  }
  body.replaceChildren(rows);
  if (focusSeq !== null) {
    const target = body.querySelector('button[data-seq="' + focusSeq + '"]') || body.querySelector("button");
    target.focus({ preventScroll: true });
  }
  el("older").disabled = oldest === firstSeq();
  el("newer").disabled = newest === lastSeq();
  el("latest").disabled = selectedSeq === null;
  const entry = entryAt(selected);
  setText(el("entry-title"), "Record #" + selected);
  setText(el("entry-time"), entry.timestamp_us.toLocaleString("en-US") + " µs");
  const fields = [
    ["Event", eventLabels[entry.event_kind]],
    ["Transition", transition(entry)],
    ["Fault mask", formatHex32(entry.fault_mask)],
    ["Faults", decodeFaults(entry.fault_mask).join(", ") || "None"],
    ["Voted force", entry.voted_force_mn + " mN"],
    ["Voted flow", entry.voted_flow_ulh + " µL/h"],
    ["Previous CRC", formatHex32(entry.prev_crc32c)],
    ["Stored CRC", formatHex32(entry.chain_crc32c)],
  ];
  const details = document.createDocumentFragment();
  for (const [label, value] of fields) {
    const dt = document.createElement("dt");
    const dd = document.createElement("dd");
    dt.textContent = label;
    dd.textContent = value;
    details.append(dt, dd);
  }
  el("entry-fields").replaceChildren(details);
  setText(el("btn-tamper"), damagedSeq === null ? "Flip 1 Black-Box Bit · Tamper Test" : "Restore bit in record #" + damagedSeq);
  setText(el("tamper-help"), damagedSeq === null
    ? "Flip the low bit of the selected record’s voted force to test the CRC-32C chain."
    : "Record #" + damagedSeq + " changed. Its stored checksum is unchanged. Restore the bit to verify the chain again.");
}

function selectRecord(seq, end) {
  selectedSeq = seq;
  pageEnd = end;
  renderRing();
  animate(el("entry-fields"), { x: 4 });
}

// Keep the row under the pointer or keyboard focus still as checkpoints arrive.
function holdPage() {
  if (pageEnd !== null) return;
  pageEnd = selectedSeq = lastSeq();
  el("latest").disabled = false;
}
el("bb-tbody").addEventListener("pointerdown", holdPage);
el("bb-tbody").addEventListener("focusin", holdPage);
el("bb-tbody").addEventListener("click", (event) => {
  const row = event.target.closest("tr");
  if (row) selectRecord(Number(row.dataset.seq), pageEnd ?? lastSeq());
});
el("older").addEventListener("click", () => {
  const end = (pageEnd ?? lastSeq()) - pageSize;
  selectRecord(end, end);
});
el("newer").addEventListener("click", () => {
  const end = Math.min(lastSeq(), pageEnd + pageSize);
  selectRecord(end, end);
});
el("latest").addEventListener("click", () => selectRecord(null, null));
el("btn-tamper").addEventListener("click", () => {
  const seq = damagedSeq ?? selectedSeq ?? lastSeq();
  entryAt(seq).voted_force_mn ^= 1;
  damagedSeq = damagedSeq === null ? seq : null;
  selectedSeq = seq;
  pageEnd = Math.min(lastSeq(), seq + pageSize - 1);
  verifyRing(true);
});

// Use only the pinned artifacts for latency distributions. The summary in the
// HTML remains readable when the page cannot fetch its local JSON files.
async function loadBenchmarks() {
  const files = ["ci_gcc_results.json", "ci_clang_asan_results.json"];
  for (const file of files) {
    const url = "benchmarks/" + file;
    const container = el("ci-tables");
    try {
      if (location.protocol === "file:") throw new Error("Local files");
      const response = await fetch(url);
      if (!response.ok) throw new Error(response.statusText);
      const data = await response.json();
      const table = document.createElement("table");
      table.createCaption().textContent = data.compiler;
      const header = table.createTHead().insertRow();
      for (const label of ["Operation", "p50", "p95", "p99", "Max"]) {
        const th = document.createElement("th");
        th.textContent = label;
        header.append(th);
      }
      const body = table.createTBody();
      for (const op of data.operations) {
        const row = body.insertRow();
        for (const value of [op.name, op.p50_ns, op.p95_ns, op.p99_ns, op.max_ns]) {
          row.insertCell().textContent = value.toLocaleString("en-US");
        }
      }
      container.append(table);
    } catch {
      const link = document.createElement("a");
      link.href = url;
      link.textContent = "Open pinned artifact · " + file;
      container.append(link);
    }
  }
}

function activateTab(tab) {
  for (const item of tabs) {
    const on = tab === item;
    item.setAttribute("aria-selected", String(on));
    item.tabIndex = on ? 0 : -1;
    el(item.getAttribute("aria-controls")).hidden = !on;
  }
  animate(el(tab.getAttribute("aria-controls")), { y: 4 });
}

tabs.forEach((tab, index) => {
  tab.addEventListener("click", () => activateTab(tab));
  tab.addEventListener("keydown", (event) => {
    const next = {
      ArrowLeft: (index + tabs.length - 1) % tabs.length,
      ArrowRight: (index + 1) % tabs.length,
      Home: 0, End: tabs.length - 1,
    }[event.key];
    if (next === undefined) return;
    event.preventDefault();
    tabs[next].focus();
    activateTab(tabs[next]);
  });
});

function applyInputs(ticks = 1) {
  for (const button of faultButtons) {
    button.setAttribute("aria-pressed", String(activeInjections.has(button.dataset.fault)));
  }
  previousTime = null;
  advance(ticks);
}

function boot(ticks) {
  activeInjections.clear();
  highlightTrace(null);
  samples.fill(undefined);
  selectedSeq = pageEnd = damagedSeq = null;
  verifiedSeq = -1;
  sup.init(1000);
  sup.arm(1100);
  sup.activate(1200);
  applyInputs(ticks);
}

el("btn-toggle").addEventListener("click", () => setRunning(!running));
el("btn-step").addEventListener("click", () => {
  setRunning(false);
  advance();
});
el("btn-reset").addEventListener("click", () => boot(1));
for (const button of faultButtons) {
  button.addEventListener("click", () => {
    const key = button.dataset.fault;
    if (!activeInjections.delete(key)) activeInjections.add(key);
    applyInputs();
  });
}
el("btn-clear-faults").addEventListener("click", () => {
  activeInjections.clear();
  applyInputs(RECOVERY_CLEAN_TICKS);
});
el("btn-ack").addEventListener("click", () => {
  const timestamp = nextTimestamp();
  if (sup.ackRecovery(CONSTANTS.ACK_CONFIRM_MAGIC, timestamp - 100)) {
    sup.activate(timestamp - 50);
    applyInputs();
  }
});

document.addEventListener("visibilitychange", () => { previousTime = null; });
window.addEventListener("resize", drawScopes);
const observer = new ResizeObserver(drawScopes);
for (const { canvas } of monitors) observer.observe(canvas);

// Prime both traces using real twin steps. A cold reboot starts at the first tick.
boot(historySize);
playbackId = requestAnimationFrame(playback);
loadBenchmarks();
enhance();
