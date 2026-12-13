import fs from "node:fs";
import path from "node:path";
import assert from "node:assert/strict";
import {
  CONSTANTS,
  STATE,
  STATE_NAMES,
  FAULT,
  PulseMedSupervisor,
  formatHex32,
} from "../docs/lib/pulsemed-twin.mjs";

const root = path.resolve(import.meta.dirname, "..");

function runTwinSelfTests() {
  const sup = new PulseMedSupervisor(1000);
  assert.equal(sup.state, STATE.INIT);
  assert.equal(sup.arm(1100), true);
  assert.equal(sup.activate(1200), true);

  // Nominal
  const cmd1 = sup.step({
    timestamp_us: 2000,
    loop_exec_us: 40,
    force_mn: [4200, 4220, 4190],
    flow_ulh: [25000, 25100, 24950],
    pressure_pa: 18500,
    bubble_ul: 0,
    hw_estop_asserted: 0,
  });
  assert.equal(sup.state, STATE.ACTIVE);
  assert.equal(cmd1.clamp_engaged, 0);
  assert.equal(cmd1.cmd_force_mn, 4200);

  // Single channel force drift -> isolated
  const cmd2 = sup.step({
    timestamp_us: 3000,
    loop_exec_us: 40,
    force_mn: [4200, 4240, 9900],
    flow_ulh: [25000, 25100, 24950],
    pressure_pa: 18500,
    bubble_ul: 0,
    hw_estop_asserted: 0,
  });
  assert.equal(sup.state, STATE.DEGRADED_TMR);
  assert.equal(cmd2.force_healthy_mask, 0x3);
  assert.equal(cmd2.cmd_force_mn, 4220);

  // Dual channel divergence -> immediate EMERGENCY_CLAMP
  const cmd3 = sup.step({
    timestamp_us: 4000,
    loop_exec_us: 40,
    force_mn: [1500, 4800, 9200],
    flow_ulh: [25000, 25100, 24950],
    pressure_pa: 18500,
    bubble_ul: 0,
    hw_estop_asserted: 0,
  });
  assert.equal(sup.state, STATE.EMERGENCY_CLAMP);
  assert.equal(cmd3.clamp_engaged, 1);
  assert.equal(cmd3.valve_closed, 1);
  assert.equal(cmd3.cmd_force_mn, 0);

  // Recovery blocked before 5 clean ticks
  assert.equal(sup.ackRecovery(CONSTANTS.ACK_CONFIRM_MAGIC, 4500), false);
  for (let i = 0; i < CONSTANTS.RECOVERY_CLEAN_TICKS; i++) {
    sup.step({
      timestamp_us: 5000 + i * 1000,
      loop_exec_us: 35,
      force_mn: [4100, 4120, 4090],
      flow_ulh: [24000, 24100, 23950],
      pressure_pa: 18000,
      bubble_ul: 0,
      hw_estop_asserted: 0,
    });
  }
  assert.equal(sup.ackRecovery(0xBAD00000, 9500), false);
  assert.equal(sup.ackRecovery(CONSTANTS.ACK_CONFIRM_MAGIC, 9600), true);
  assert.equal(sup.state, STATE.ARMED);

  const ver = sup.verifyBlackbox();
  assert.equal(ver.ok, true);
  // Tamper check
  sup.blackbox[0].voted_force_mn ^= 1;
  assert.equal(sup.verifyBlackbox().ok, false);
  console.log("PASS: JS Twin self-tests & CRC-32C tamper detection.");
}

function runQnx8StructuralAudit() {
  const resmgr = fs.readFileSync(path.join(root, "src/qnx8/pulsemed_resmgr.c"), "utf8");
  const secpol = fs.readFileSync(path.join(root, "qnx8/pulsemed.secpol"), "utf8");
  const buildX86 = fs.readFileSync(path.join(root, "qnx8/pulsemed_x86_64.build"), "utf8");
  const buildArm = fs.readFileSync(path.join(root, "qnx8/pulsemed_aarch64le.build"), "utf8");

  // QNX OS 8.0 required native primitives
  for (const token of [
    "ChannelCreate(_NTO_CHF_FIXED_PRIORITY",
    "SIGEV_PULSE_INIT",
    "PTHREAD_PRIO_INHERIT",
    "SCHED_FIFO",
    "resmgr_attach",
    "secpol_transition_type",
    "procmgr_ability",
    "DCMD_PULSEMED_GET_STATE",
    "DCMD_PULSEMED_SUBMIT_FRAME",
    "DCMD_PULSEMED_ACK_RECOVERY",
    "DCMD_PULSEMED_VERIFY_BLACKBOX",
  ]) {
    assert.ok(resmgr.includes(token), `Missing QNX 8.0 primitive in resmgr: ${token}`);
  }

  // Ensure zero discontinued QNX 7.1 APS API calls
  for (const banned of ["SCHED_APS_", "sched_aps.h", "aps_create_partition"]) {
    assert.ok(!resmgr.includes(banned), `Discontinued QNX 7.1 APS symbol found: ${banned}`);
  }

  // Verify secpol types and mount boundaries
  for (const token of [
    "type pulsemed_super_init_t;",
    "type pulsemed_super_t;",
    "type pulsemed_sensor_t;",
    "type pulsemed_ui_t;",
    "allow_attach pulsemed_super_init_t /dev/pulsemed0;",
  ]) {
    assert.ok(secpol.includes(token), `Missing secpol rule: ${token}`);
  }

  // Verify both x86_64 QEMU and aarch64le RPi5 buildfiles reference secpol + nonroot user + resmgr
  for (const [name, content] of [["x86_64", buildX86], ["aarch64le", buildArm]]) {
    assert.ok(content.includes("secpolpush /etc/system/config/pulsemed.secpol.bin"), `${name} missing secpolpush`);
    assert.ok(content.includes("-T pulsemed_super_init_t -u 1001:1001"), `${name} missing non-root secpol launch`);
    assert.ok(content.includes("waitfor /dev/pulsemed0"), `${name} missing waitfor`);
  }
  console.log("PASS: QNX OS 8.0 native resmgr, secpol, and x86_64/aarch64le IFS structural audit.");
}

function compareGoldenTrace(tracePath) {
  const trace = JSON.parse(fs.readFileSync(tracePath, "utf8"));
  assert.equal(trace.blackbox_verified, true, "C11 golden trace blackbox must be verified");
  const sup = new PulseMedSupervisor(1000);
  sup.arm(1100);
  sup.activate(1200);

  for (const row of trace.ticks) {
    if (row.scenario.startsWith("recovery_")) {
      assert.equal(sup.ackRecovery(CONSTANTS.ACK_CONFIRM_MAGIC, row.ts_us - 100), true,
        `Tick ${row.tick}: ackRecovery failed`);
      assert.equal(sup.activate(row.ts_us - 50), true,
        `Tick ${row.tick}: activate failed`);
    }
    const cmd = sup.step({
      timestamp_us: row.ts_us,
      loop_exec_us: row.exec_us,
      force_mn: row.force_in,
      flow_ulh: row.flow_in,
      pressure_pa: row.pressure_pa,
      bubble_ul: row.bubble_ul,
      hw_estop_asserted: row.estop,
    });
    assert.equal(sup.stateName(), row.state, `Tick ${row.tick} state mismatch`);
    assert.equal(sup.active_faults, row.faults, `Tick ${row.tick} faults mismatch`);
    assert.equal(cmd.cmd_force_mn, row.cmd_force, `Tick ${row.tick} cmd_force mismatch`);
    assert.equal(cmd.cmd_flow_ulh, row.cmd_flow, `Tick ${row.tick} cmd_flow mismatch`);
    assert.equal(cmd.clamp_engaged, row.clamp, `Tick ${row.tick} clamp mismatch`);
    assert.equal(cmd.valve_closed, row.valve_closed, `Tick ${row.tick} valve mismatch`);
    assert.equal(cmd.force_healthy_mask, row.force_mask, `Tick ${row.tick} force_mask mismatch`);
    assert.equal(cmd.flow_healthy_mask, row.flow_mask, `Tick ${row.tick} flow_mask mismatch`);
    assert.equal(sup.bb_write_seq, row.bb_seq, `Tick ${row.tick} bb_seq mismatch`);
    assert.equal(formatHex32(sup.bb_tail_crc32c), row.bb_crc, `Tick ${row.tick} CRC-32C chain mismatch`);
  }
  const ver = sup.verifyBlackbox();
  assert.equal(ver.ok, true);
  assert.equal(ver.count, trace.blackbox_records);
  assert.equal(formatHex32(sup.bb_tail_crc32c), trace.final_crc32c);
  console.log(`PASS: Bit-exact parity across all ${trace.ticks.length} ticks (final CRC-32C = ${trace.final_crc32c}).`);
}

runTwinSelfTests();
runQnx8StructuralAudit();
const traceArg = process.argv[2];
if (traceArg && fs.existsSync(traceArg)) {
  compareGoldenTrace(traceArg);
} else {
  console.log("INFO: No C11 golden trace path passed; skipped C11 parity step (runs in GitHub Actions CI).");
}
