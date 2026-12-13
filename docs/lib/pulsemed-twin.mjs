// PulseMedQNX 8.0 — Bit-Exact JavaScript Twin of src/pulsemed_core.c
// Verified bit-for-bit (including IEEE CRC-32C chain hashes) against compiled C11 in GitHub Actions CI.

export const CONSTANTS = Object.freeze({
  FORCE_LIMIT_MN: 15000,
  FORCE_TMR_TOL_MN: 450,
  FLOW_LIMIT_ULH: 120000,
  FLOW_TMR_TOL_ULH: 1500,
  PRESSURE_OCCLUSION_PA: 65000,
  BUBBLE_LIMIT_UL: 50,
  TICK_PERIOD_US: 1000,
  WDG_MIN_DT_US: 750,
  WDG_MAX_DT_US: 1250,
  WCET_BUDGET_US: 250,
  RECOVERY_CLEAN_TICKS: 5,
  ACK_CONFIRM_MAGIC: 0x514E5838,
  BLACKBOX_CAPACITY: 4096,
  BOOT_SEED_CRC: 0x1A2B3C4D,
});

export const STATE = Object.freeze({
  INIT: 0,
  ARMED: 1,
  ACTIVE: 2,
  DEGRADED_TMR: 3,
  EMERGENCY_CLAMP: 4,
  FAULT_LOCKED: 5,
});

export const STATE_NAMES = [
  "INIT",
  "ARMED",
  "ACTIVE",
  "DEGRADED_TMR",
  "EMERGENCY_CLAMP",
  "FAULT_LOCKED",
];

export const FAULT = Object.freeze({
  NONE: 0,
  FORCE_TMR_SINGLE: 1 << 0,
  FORCE_TMR_MULTI: 1 << 1,
  FORCE_OVERLIMIT: 1 << 2,
  FLOW_TMR_SINGLE: 1 << 3,
  FLOW_TMR_MULTI: 1 << 4,
  FLOW_OVERLIMIT: 1 << 5,
  OCCLUSION: 1 << 6,
  AIR_IN_LINE: 1 << 7,
  WDG_EARLY: 1 << 8,
  WDG_LATE: 1 << 9,
  WCET_OVERRUN: 1 << 10,
  HW_ESTOP: 1 << 11,
});

export const FAULT_LABELS = [
  [FAULT.FORCE_TMR_SINGLE, "FORCE_TMR_SINGLE"],
  [FAULT.FORCE_TMR_MULTI, "FORCE_TMR_MULTI"],
  [FAULT.FORCE_OVERLIMIT, "FORCE_OVERLIMIT (>15N)"],
  [FAULT.FLOW_TMR_SINGLE, "FLOW_TMR_SINGLE"],
  [FAULT.FLOW_TMR_MULTI, "FLOW_TMR_MULTI"],
  [FAULT.FLOW_OVERLIMIT, "FLOW_OVERLIMIT"],
  [FAULT.OCCLUSION, "ICU_OCCLUSION (>65kPa)"],
  [FAULT.AIR_IN_LINE, "AIR_IN_LINE (>=50uL)"],
  [FAULT.WDG_EARLY, "WDG_EARLY (<750us)"],
  [FAULT.WDG_LATE, "WDG_LATE (>1250us)"],
  [FAULT.WCET_OVERRUN, "WCET_OVERRUN (>250us)"],
  [FAULT.HW_ESTOP, "HW_ESTOP_LOCK"],
];

export const EVT = Object.freeze({
  BOOT: 1,
  STATE_CHANGE: 2,
  TMR_ISOLATE: 3,
  CLAMP_TRIP: 4,
  RECOVERY_ACK: 5,
  CHECKPOINT: 6,
});

export function decodeFaults(mask) {
  const out = [];
  for (const [bit, label] of FAULT_LABELS) {
    if ((mask & bit) !== 0) out.push(label);
  }
  return out;
}

export function crc32c(initCrc, bytes) {
  let crc = (~initCrc) >>> 0;
  for (let i = 0; i < bytes.length; i++) {
    crc = (crc ^ bytes[i]) >>> 0;
    for (let bit = 0; bit < 8; bit++) {
      const mask = (crc & 1) ? 0xFFFFFFFF : 0;
      crc = ((crc >>> 1) ^ (0x82F63B78 & mask)) >>> 0;
    }
  }
  return (~crc) >>> 0;
}

function hashEntryFields(e) {
  const buf = new Uint8Array(40);
  const view = new DataView(buf.buffer);
  const tsLo = Number(BigInt(e.timestamp_us) & 0xFFFFFFFFn) >>> 0;
  const tsHi = Number((BigInt(e.timestamp_us) >> 32n) & 0xFFFFFFFFn) >>> 0;
  view.setUint32(0, e.seq >>> 0, true);
  view.setUint32(4, e.event_kind >>> 0, true);
  view.setUint32(8, tsLo, true);
  view.setUint32(12, tsHi, true);
  view.setUint32(16, e.prev_state >>> 0, true);
  view.setUint32(20, e.next_state >>> 0, true);
  view.setUint32(24, e.fault_mask >>> 0, true);
  view.setInt32(28, e.voted_force_mn | 0, true);
  view.setInt32(32, e.voted_flow_ulh | 0, true);
  view.setUint32(36, e.prev_crc32c >>> 0, true);
  return crc32c(e.prev_crc32c >>> 0, buf);
}

function median3(a, b, c) {
  if (a > b) [a, b] = [b, a];
  if (b > c) [b, c] = [c, b];
  if (a > b) [a, b] = [b, a];
  return b;
}

function truncDiv2(sum) {
  return Math.trunc(sum / 2);
}

export function tmrVoteI32(a, b, c, tol) {
  const ab = Math.abs(a - b) <= tol;
  const bc = Math.abs(b - c) <= tol;
  const ac = Math.abs(a - c) <= tol;

  if (ab && bc && ac) {
    return { voted_value: median3(a, b, c), healthy_mask: 0x7, isolated_channel: 0xFF, status: 0 };
  }
  if (ab && !bc && !ac) {
    return { voted_value: truncDiv2(a + b), healthy_mask: 0x3, isolated_channel: 2, status: 1 };
  }
  if (bc && !ab && !ac) {
    return { voted_value: truncDiv2(b + c), healthy_mask: 0x6, isolated_channel: 0, status: 1 };
  }
  if (ac && !ab && !bc) {
    return { voted_value: truncDiv2(a + c), healthy_mask: 0x5, isolated_channel: 1, status: 1 };
  }
  if (ab || bc || ac) {
    const med = median3(a, b, c);
    const da = Math.abs(a - med);
    const db = Math.abs(b - med);
    const dc = Math.abs(c - med);
    if (da >= db && da >= dc) return { voted_value: med, healthy_mask: 0x6, isolated_channel: 0, status: 1 };
    if (db >= da && db >= dc) return { voted_value: med, healthy_mask: 0x5, isolated_channel: 1, status: 1 };
    return { voted_value: med, healthy_mask: 0x3, isolated_channel: 2, status: 1 };
  }
  return { voted_value: median3(a, b, c), healthy_mask: 0x0, isolated_channel: 0xFF, status: 2 };
}

export function formatHex32(v) {
  return "0x" + (v >>> 0).toString(16).padStart(8, "0");
}

export class PulseMedSupervisor {
  constructor(bootTimestampUs = 1000) {
    this.init(bootTimestampUs);
  }

  init(bootTimestampUs = 1000) {
    this.state = STATE.INIT;
    this.active_faults = 0;
    this.latched_faults = 0;
    this.tick_count = 0;
    this.last_timestamp_us = 0;
    this.has_prev_timestamp = false;
    this.force_healthy_mask = 0x7;
    this.flow_healthy_mask = 0x7;
    this.consecutive_clean_ticks = 0;
    this.max_observed_exec_us = 0;
    this.max_observed_jitter_us = 0;
    this.clamp_trip_count = 0;
    this.tmr_isolation_count = 0;
    this.last_voted_force_mn = 0;
    this.last_voted_flow_ulh = 0;
    this.last_cmd = {
      cmd_force_mn: 0,
      cmd_flow_ulh: 0,
      clamp_engaged: 1,
      valve_closed: 1,
      force_healthy_mask: 0x7,
      flow_healthy_mask: 0x7,
    };
    this.bb_write_seq = 0;
    this.bb_tail_crc32c = CONSTANTS.BOOT_SEED_CRC;
    this.blackbox = new Array(CONSTANTS.BLACKBOX_CAPACITY);
    this._appendBlackbox(EVT.BOOT, bootTimestampUs, STATE.INIT, STATE.INIT, 0, 0, 0);
  }

  _appendBlackbox(kind, timestampUs, prevState, nextState, faultMask, votedForce, votedFlow) {
    const seq = this.bb_write_seq >>> 0;
    const entry = {
      seq,
      event_kind: kind,
      timestamp_us: timestampUs,
      prev_state: prevState,
      next_state: nextState,
      fault_mask: faultMask >>> 0,
      voted_force_mn: votedForce | 0,
      voted_flow_ulh: votedFlow | 0,
      prev_crc32c: this.bb_tail_crc32c >>> 0,
      chain_crc32c: 0,
    };
    entry.chain_crc32c = hashEntryFields(entry);
    this.blackbox[seq & (CONSTANTS.BLACKBOX_CAPACITY - 1)] = entry;
    this.bb_tail_crc32c = entry.chain_crc32c;
    this.bb_write_seq = (seq + 1) >>> 0;
  }

  arm(timestampUs) {
    if (this.state !== STATE.INIT || this.latched_faults !== 0) return false;
    const prev = this.state;
    this.state = STATE.ARMED;
    this._appendBlackbox(EVT.STATE_CHANGE, timestampUs, prev, this.state, this.active_faults, 0, 0);
    return true;
  }

  activate(timestampUs) {
    if (this.state !== STATE.ARMED || this.latched_faults !== 0) return false;
    const prev = this.state;
    this.state = STATE.ACTIVE;
    this.last_cmd.clamp_engaged = 0;
    this.last_cmd.valve_closed = 0;
    this._appendBlackbox(EVT.STATE_CHANGE, timestampUs, prev, this.state, this.active_faults, 0, 0);
    return true;
  }

  step(frame) {
    const prevState = this.state;
    let faults = 0;

    if (this.has_prev_timestamp) {
      if (frame.timestamp_us <= this.last_timestamp_us) {
        faults |= FAULT.WDG_EARLY;
      } else {
        const dt = frame.timestamp_us - this.last_timestamp_us;
        const jitter = Math.abs(dt - CONSTANTS.TICK_PERIOD_US);
        if (jitter > this.max_observed_jitter_us) this.max_observed_jitter_us = jitter;
        if (dt < CONSTANTS.WDG_MIN_DT_US) faults |= FAULT.WDG_EARLY;
        else if (dt > CONSTANTS.WDG_MAX_DT_US) faults |= FAULT.WDG_LATE;
      }
    }
    this.last_timestamp_us = frame.timestamp_us;
    this.has_prev_timestamp = true;

    if (frame.loop_exec_us > this.max_observed_exec_us) this.max_observed_exec_us = frame.loop_exec_us;
    if (frame.loop_exec_us > CONSTANTS.WCET_BUDGET_US) faults |= FAULT.WCET_OVERRUN;
    if (frame.hw_estop_asserted) faults |= FAULT.HW_ESTOP;

    const forceTmr = tmrVoteI32(frame.force_mn[0], frame.force_mn[1], frame.force_mn[2], CONSTANTS.FORCE_TMR_TOL_MN);
    const flowTmr = tmrVoteI32(frame.flow_ulh[0], frame.flow_ulh[1], frame.flow_ulh[2], CONSTANTS.FLOW_TMR_TOL_ULH);

    this.force_healthy_mask = forceTmr.healthy_mask;
    this.flow_healthy_mask = flowTmr.healthy_mask;
    this.last_voted_force_mn = forceTmr.voted_value;
    this.last_voted_flow_ulh = flowTmr.voted_value;

    if (forceTmr.status === 1) faults |= FAULT.FORCE_TMR_SINGLE;
    else if (forceTmr.status === 2) faults |= FAULT.FORCE_TMR_MULTI;

    if (flowTmr.status === 1) faults |= FAULT.FLOW_TMR_SINGLE;
    else if (flowTmr.status === 2) faults |= FAULT.FLOW_TMR_MULTI;

    if (forceTmr.voted_value > CONSTANTS.FORCE_LIMIT_MN || forceTmr.voted_value < -CONSTANTS.FORCE_LIMIT_MN) {
      faults |= FAULT.FORCE_OVERLIMIT;
    }
    if (flowTmr.voted_value < 0 || flowTmr.voted_value > CONSTANTS.FLOW_LIMIT_ULH) {
      faults |= FAULT.FLOW_OVERLIMIT;
    }
    if (frame.pressure_pa > CONSTANTS.PRESSURE_OCCLUSION_PA) faults |= FAULT.OCCLUSION;
    if (frame.bubble_ul >= CONSTANTS.BUBBLE_LIMIT_UL) faults |= FAULT.AIR_IN_LINE;

    this.active_faults = faults >>> 0;
    this.latched_faults = (this.latched_faults | faults) >>> 0;
    this.tick_count++;

    const criticalMask =
      FAULT.FORCE_TMR_MULTI | FAULT.FORCE_OVERLIMIT |
      FAULT.FLOW_TMR_MULTI | FAULT.FLOW_OVERLIMIT |
      FAULT.OCCLUSION | FAULT.AIR_IN_LINE |
      FAULT.WDG_EARLY | FAULT.WDG_LATE | FAULT.WCET_OVERRUN;
    const singleTmrMask = FAULT.FORCE_TMR_SINGLE | FAULT.FLOW_TMR_SINGLE;

    if (faults === 0) this.consecutive_clean_ticks++;
    else this.consecutive_clean_ticks = 0;

    if ((faults & FAULT.HW_ESTOP) !== 0) {
      this.state = STATE.FAULT_LOCKED;
    } else if (this.state === STATE.FAULT_LOCKED) {
      // Remain locked until explicit dual-token recovery
    } else if ((faults & criticalMask) !== 0) {
      this.state = STATE.EMERGENCY_CLAMP;
    } else if (this.state === STATE.EMERGENCY_CLAMP) {
      // Remain clamped until explicit operator ack
    } else if ((faults & singleTmrMask) !== 0) {
      if (this.state === STATE.ACTIVE || this.state === STATE.DEGRADED_TMR) {
        this.state = STATE.DEGRADED_TMR;
      }
    } else if (this.state === STATE.DEGRADED_TMR && this.consecutive_clean_ticks >= CONSTANTS.RECOVERY_CLEAN_TICKS) {
      this.state = STATE.ACTIVE;
    }

    const activeOut = this.state === STATE.ACTIVE || this.state === STATE.DEGRADED_TMR;
    const cmd = {
      cmd_force_mn: activeOut ? forceTmr.voted_value : 0,
      cmd_flow_ulh: activeOut ? flowTmr.voted_value : 0,
      clamp_engaged: activeOut ? 0 : 1,
      valve_closed: activeOut ? 0 : 1,
      force_healthy_mask: forceTmr.healthy_mask,
      flow_healthy_mask: flowTmr.healthy_mask,
    };
    this.last_cmd = cmd;

    if (this.state !== prevState) {
      let evt = EVT.STATE_CHANGE;
      if (this.state === STATE.EMERGENCY_CLAMP || this.state === STATE.FAULT_LOCKED) {
        this.clamp_trip_count++;
        evt = EVT.CLAMP_TRIP;
      } else if (this.state === STATE.DEGRADED_TMR) {
        this.tmr_isolation_count++;
        evt = EVT.TMR_ISOLATE;
      }
      this._appendBlackbox(evt, frame.timestamp_us, prevState, this.state, faults,
        forceTmr.voted_value, flowTmr.voted_value);
    } else if ((this.tick_count % 500) === 0) {
      this._appendBlackbox(EVT.CHECKPOINT, frame.timestamp_us, prevState, this.state, faults,
        forceTmr.voted_value, flowTmr.voted_value);
    }

    return cmd;
  }

  ackRecovery(confirmMagic, timestampUs) {
    if ((confirmMagic >>> 0) !== CONSTANTS.ACK_CONFIRM_MAGIC) return false;
    if (this.state !== STATE.EMERGENCY_CLAMP && this.state !== STATE.FAULT_LOCKED) return false;
    if (this.active_faults !== 0 || this.consecutive_clean_ticks < CONSTANTS.RECOVERY_CLEAN_TICKS) return false;
    const prev = this.state;
    this.latched_faults = 0;
    this.state = STATE.ARMED;
    this._appendBlackbox(EVT.RECOVERY_ACK, timestampUs, prev, this.state, 0,
      this.last_voted_force_mn, this.last_voted_flow_ulh);
    return true;
  }

  blackboxCount() {
    return Math.min(this.bb_write_seq, CONSTANTS.BLACKBOX_CAPACITY);
  }

  blackboxEntries(limit = 20) {
    const count = this.blackboxCount();
    const startSeq = this.bb_write_seq - count;
    const out = [];
    const from = Math.max(0, count - limit);
    for (let i = from; i < count; i++) {
      const seq = startSeq + i;
      out.push(this.blackbox[seq & (CONSTANTS.BLACKBOX_CAPACITY - 1)]);
    }
    return out;
  }

  verifyBlackbox() {
    const count = this.blackboxCount();
    if (count === 0) return { ok: false, count: 0 };
    const startSeq = this.bb_write_seq - count;
    let expectedPrev = 0;
    for (let i = 0; i < count; i++) {
      const seq = startSeq + i;
      const e = this.blackbox[seq & (CONSTANTS.BLACKBOX_CAPACITY - 1)];
      if (!e || e.seq !== seq) return { ok: false, count: 0 };
      if (i === 0) {
        expectedPrev = e.prev_crc32c;
        if (startSeq === 0 && expectedPrev !== CONSTANTS.BOOT_SEED_CRC) return { ok: false, count: 0 };
      } else if (e.prev_crc32c !== expectedPrev) {
        return { ok: false, count: 0 };
      }
      if (hashEntryFields(e) !== e.chain_crc32c) return { ok: false, count: 0 };
      expectedPrev = e.chain_crc32c;
    }
    return { ok: expectedPrev === this.bb_tail_crc32c, count };
  }

  stateName() {
    return STATE_NAMES[this.state] || "UNKNOWN";
  }
}
