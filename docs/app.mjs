import {
  CONSTANTS,
  STATE,
  STATE_NAMES,
  PulseMedSupervisor,
  decodeFaults,
  formatHex32,
} from "./lib/pulsemed-twin.mjs";

const sup = new PulseMedSupervisor(1000);
sup.arm(1100);
sup.activate(1200);

let running = true;
let simTick = 0;
let simTs = 2000;
let activeInjections = new Set();

const HISTORY = 120;
const histForce = [];
const histFlow = [];

const el = (id) => document.getElementById(id);

function buildFrame() {
  const phase = simTick * 0.14;
  const baseF = Math.round(4200 + Math.sin(phase) * 1800);
  const baseQ = Math.round(25000 + Math.cos(phase * 0.5) * 2400);
  const frame = {
    timestamp_us: simTs,
    loop_exec_us: 38 + (simTick % 7),
    force_mn: [baseF + 18, baseF - 14, baseF + 6],
    flow_ulh: [baseQ + 90, baseQ - 70, baseQ + 20],
    pressure_pa: 18500 + Math.round(Math.sin(phase * 0.7) * 1400),
    bubble_ul: 0,
    hw_estop_asserted: 0,
  };

  if (activeInjections.has("force_ch2")) frame.force_mn[2] = baseF + 4200;
  if (activeInjections.has("flow_ch0")) frame.flow_ulh[0] = 0;
  if (activeInjections.has("dual_force")) {
    frame.force_mn[0] = 1400;
    frame.force_mn[1] = 5200;
    frame.force_mn[2] = 9800;
  }
  if (activeInjections.has("occlusion")) frame.pressure_pa = 72000;
  if (activeInjections.has("bubble")) frame.bubble_ul = 65;
  if (activeInjections.has("wcet")) frame.loop_exec_us = 295;
  if (activeInjections.has("estop")) frame.hw_estop_asserted = 1;

  return frame;
}

function stepOnce() {
  const frame = buildFrame();
  const cmd = sup.step(frame);
  histForce.push({
    f0: frame.force_mn[0] / 1000,
    f1: frame.force_mn[1] / 1000,
    f2: frame.force_mn[2] / 1000,
    voted: cmd.cmd_force_mn / 1000,
    clamped: cmd.clamp_engaged === 1,
  });
  histFlow.push({
    flow: cmd.cmd_flow_ulh / 1000,
    press: frame.pressure_pa / 1000,
    clamped: cmd.valve_closed === 1,
  });
  if (histForce.length > HISTORY) histForce.shift();
  if (histFlow.length > HISTORY) histFlow.shift();
  simTick++;
  simTs += 1000;
  render(frame, cmd);
}

function setLed(id, ok) {
  const node = el(id);
  node.classList.toggle("isolated", !ok);
}

function render(frame, cmd) {
  const st = sup.state;
  const pill = el("state-pill");
  pill.className = "pill " + (
    st === STATE.ACTIVE ? "state-active" :
    st === STATE.DEGRADED_TMR ? "state-degraded" :
    st === STATE.ARMED || st === STATE.INIT ? "state-armed" : "state-clamp"
  );
  el("state-text").textContent = sup.stateName();
  el("tick-count").textContent = String(sup.tick_count);
  el("clamp-pill").textContent = cmd.clamp_engaged ? "CLAMP: ENGAGED (0 N)" : "CLAMP: OPEN";

  const ver = sup.verifyBlackbox();
  const bbPill = el("bb-pill");
  bbPill.textContent = ver.ok ? `CRC-32C: VERIFIED (${ver.count})` : "CRC-32C: TAMPER DETECTED";
  bbPill.className = "pill mono " + (ver.ok ? "state-active" : "state-clamp");
  el("bb-tail").textContent = `Tail ${formatHex32(sup.bb_tail_crc32c)}`;

  setLed("led-f0", (cmd.force_healthy_mask & 1) !== 0);
  setLed("led-f1", (cmd.force_healthy_mask & 2) !== 0);
  setLed("led-f2", (cmd.force_healthy_mask & 4) !== 0);
  setLed("led-q0", (cmd.flow_healthy_mask & 1) !== 0);
  setLed("led-q1", (cmd.flow_healthy_mask & 2) !== 0);
  setLed("led-q2", (cmd.flow_healthy_mask & 4) !== 0);

  el("val-force").textContent = `${(cmd.cmd_force_mn / 1000).toFixed(2)} N`;
  el("val-flow").textContent = `${(cmd.cmd_flow_ulh / 1000).toFixed(1)} mL/h`;
  el("val-press").textContent = `${(frame.pressure_pa / 1000).toFixed(1)} kPa · ${frame.bubble_ul} µL`;
  el("val-wcet").textContent = `${frame.loop_exec_us} µs · ${sup.consecutive_clean_ticks}`;

  const banner = el("fault-banner");
  const faults = decodeFaults(sup.active_faults);
  if (st === STATE.EMERGENCY_CLAMP || st === STATE.FAULT_LOCKED) {
    banner.className = "fault-banner alarm";
    el("fault-summary").textContent = faults.length
      ? `FAIL-CLOSED (${sup.stateName()}): ${faults.join(", ")} — actuators zeroed.`
      : `LATCHED (${sup.stateName()}): ${sup.consecutive_clean_ticks}/${CONSTANTS.RECOVERY_CLEAN_TICKS} clean ticks before Dual-Token Recovery.`;
  } else if (st === STATE.DEGRADED_TMR) {
    banner.className = "fault-banner degraded";
    el("fault-summary").textContent = `DEGRADED TMR: ${faults.join(", ")} — faulty sensor isolated, safe operation continues on 2 agreeing channels.`;
  } else {
    banner.className = "fault-banner";
    el("fault-summary").textContent = "All 6 TMR channels nominal. Surgical clamp open, ICU infusion valve delivering.";
  }

  const canRecover =
    (st === STATE.EMERGENCY_CLAMP || st === STATE.FAULT_LOCKED) &&
    sup.active_faults === 0 &&
    sup.consecutive_clean_ticks >= CONSTANTS.RECOVERY_CLEAN_TICKS;
  el("btn-ack").disabled = !canRecover;

  renderBlackbox();
  drawForceScope();
  drawFlowScope();
}

function renderBlackbox() {
  const rows = sup.blackboxEntries(12).reverse();
  const tbody = el("bb-tbody");
  tbody.innerHTML = rows.map((e) => {
    const fl = decodeFaults(e.fault_mask);
    return `<tr>
      <td>#${e.seq}</td>
      <td>${STATE_NAMES[e.prev_state]} → ${STATE_NAMES[e.next_state]}</td>
      <td>${fl.length ? fl[0] : "NONE"}</td>
      <td>${formatHex32(e.chain_crc32c)}</td>
    </tr>`;
  }).join("");
}

function drawGrid(ctx, w, h) {
  ctx.clearRect(0, 0, w, h);
  ctx.strokeStyle = "rgba(148, 163, 184, 0.12)";
  ctx.lineWidth = 1;
  for (let i = 1; i < 4; i++) {
    const y = (h / 4) * i;
    ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
  }
  for (let i = 1; i < 8; i++) {
    const x = (w / 8) * i;
    ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke();
  }
}

function plotSeries(ctx, data, getter, minV, maxV, color, width = 1.6) {
  if (data.length < 2) return;
  const w = ctx.canvas.width;
  const h = ctx.canvas.height;
  ctx.strokeStyle = color;
  ctx.lineWidth = width;
  ctx.beginPath();
  for (let i = 0; i < data.length; i++) {
    const x = (i / (HISTORY - 1)) * w;
    const v = getter(data[i]);
    const y = h - ((Math.max(minV, Math.min(maxV, v)) - minV) / (maxV - minV)) * (h - 16) - 8;
    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
  }
  ctx.stroke();
}

function drawForceScope() {
  const c = el("canvas-force");
  const ctx = c.getContext("2d");
  drawGrid(ctx, c.width, c.height);
  // 15 N hard ceiling line
  const yLim = c.height - ((15 - 0) / 18) * (c.height - 16) - 8;
  ctx.strokeStyle = "rgba(244, 63, 94, 0.65)";
  ctx.setLineDash([5, 5]);
  ctx.beginPath(); ctx.moveTo(0, yLim); ctx.lineTo(c.width, yLim); ctx.stroke();
  ctx.setLineDash([]);

  plotSeries(ctx, histForce, (d) => d.f0, 0, 18, "#2dd4bf", 1.3);
  plotSeries(ctx, histForce, (d) => d.f1, 0, 18, "#60a5fa", 1.3);
  plotSeries(ctx, histForce, (d) => d.f2, 0, 18, "#94a3b8", 1.3);
  plotSeries(ctx, histForce, (d) => d.voted, 0, 18, "#ffffff", 2.3);
}

function drawFlowScope() {
  const c = el("canvas-flow");
  const ctx = c.getContext("2d");
  drawGrid(ctx, c.width, c.height);
  // 65 kPa occlusion line (scaled 0..90)
  const yLim = c.height - ((65 - 0) / 90) * (c.height - 16) - 8;
  ctx.strokeStyle = "rgba(244, 63, 94, 0.65)";
  ctx.setLineDash([5, 5]);
  ctx.beginPath(); ctx.moveTo(0, yLim); ctx.lineTo(c.width, yLim); ctx.stroke();
  ctx.setLineDash([]);

  plotSeries(ctx, histFlow, (d) => d.flow, 0, 90, "#34d399", 2.2);
  plotSeries(ctx, histFlow, (d) => d.press, 0, 90, "#f59e0b", 1.8);
}

async function loadCiBenchmarks() {
  const statusEl = el("ci-status");
  const tbody = el("ci-tbody");
  const files = [
    "benchmarks/ci_gcc_results.json",
    "benchmarks/ci_clang_asan_results.json",
  ];
  const rows = [];
  for (const url of files) {
    try {
      const resp = await fetch(url);
      if (!resp.ok) continue;
      const data = await resp.json();
      for (const op of data.operations) {
        rows.push(`<tr>
          <td>${op.name}</td>
          <td>${data.compiler}</td>
          <td>${op.p50_ns}</td>
          <td>${op.p99_ns}</td>
          <td>${op.max_ns}</td>
        </tr>`);
      }
    } catch (_) {
      // ignore missing before CI artifacts are pinned
    }
  }
  if (rows.length) {
    statusEl.textContent = "Pinned from GitHub Actions Linux x86_64 CI";
    tbody.innerHTML = rows.join("");
  } else {
    statusEl.textContent = "Awaiting CI artifact pin";
    tbody.innerHTML = `<tr><td colspan="5">Run GitHub Actions workflow to populate measured GCC &amp; Clang ASan/UBSan histograms.</td></tr>`;
  }
}

// Event Wiring
el("btn-toggle").addEventListener("click", () => {
  running = !running;
  el("btn-toggle").textContent = running ? "Pause" : "Resume";
});
el("btn-step").addEventListener("click", () => {
  running = false;
  el("btn-toggle").textContent = "Resume";
  stepOnce();
});
el("btn-reset").addEventListener("click", () => {
  activeInjections.clear();
  histForce.length = 0;
  histFlow.length = 0;
  simTick = 0;
  simTs = 2000;
  sup.init(1000);
  sup.arm(1100);
  sup.activate(1200);
  stepOnce();
});

document.querySelectorAll("[data-fault]").forEach((btn) => {
  btn.addEventListener("click", () => {
    const key = btn.getAttribute("data-fault");
    if (activeInjections.has(key)) activeInjections.delete(key);
    else activeInjections.add(key);
    btn.classList.toggle("btn-primary", activeInjections.has(key));
    stepOnce();
  });
});

el("btn-clear-faults").addEventListener("click", () => {
  activeInjections.clear();
  document.querySelectorAll("[data-fault]").forEach((b) => b.classList.remove("btn-primary"));
  for (let i = 0; i < CONSTANTS.RECOVERY_CLEAN_TICKS; i++) stepOnce();
});

el("btn-ack").addEventListener("click", () => {
  if (sup.ackRecovery(CONSTANTS.ACK_CONFIRM_MAGIC, simTs - 100)) {
    sup.activate(simTs - 50);
    stepOnce();
  }
});

el("btn-tamper").addEventListener("click", () => {
  if (sup.blackbox[0]) {
    sup.blackbox[0].voted_force_mn ^= 1;
    stepOnce();
  }
});

document.querySelectorAll(".tab-btn").forEach((btn) => {
  btn.addEventListener("click", () => {
    const target = btn.getAttribute("data-tab");
    document.querySelectorAll(".tab-btn").forEach((b) => {
      const on = b === btn;
      b.classList.toggle("active", on);
      b.setAttribute("aria-selected", String(on));
    });
    document.querySelectorAll(".tab-panel").forEach((p) => {
      p.classList.toggle("active", p.id === `tab-${target}`);
    });
  });
});

// Seed initial trace & start 120 ms visual playback loop
for (let i = 0; i < 24; i++) stepOnce();
loadCiBenchmarks();
setInterval(() => {
  if (running) stepOnce();
}, 140);
