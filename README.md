# PulseMedQNX 8.0

[![PulseMedQNX C11 Safety Kernel & Workbench CI](https://github.com/webinstudio-plugins/pulsemed-qnx8/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/webinstudio-plugins/pulsemed-qnx8/actions/workflows/ci.yml)

[**Open the Live Clinical Workbench**](https://webinstudio-plugins.github.io/pulsemed-qnx8/) · [**Watch 1080p Live Demo**](https://youtu.be/sNhsbJS_hu0) · [C11 Safety Core](src/pulsemed_core.c) · [Native QNX OS 8.0 Resource Manager](src/qnx8/pulsemed_resmgr.c) · [QNX 8.0 Security Policy](qnx8/pulsemed.secpol)

**PulseMedQNX 8.0** is a zero-heap, deterministic **1 kHz Surgical Robotics Force-Feedback & Multi-Channel ICU Infusion Pump Safety Supervisor** engineered for **QNX OS 8.0** (Track 1: Robotics & Medical + Best Use of QNX-Specific Technologies).

## Live Clinical Workbench & Fault-Containment Captures

| Nominal 1 kHz Dual-Domain TMR | Single-Sensor Drift Isolation (`DEGRADED_TMR`) |
|---|---|
| ![Nominal 1 kHz TMR Workbench](assets/01_nominal_tmr_workbench.png) | ![Degraded TMR Force Ch.2 Isolation](assets/02_degraded_tmr_isolation.png) |

| Fail-Closed `EMERGENCY_CLAMP` & 1-Bit Tamper Proof | QNX 8.0 Priority/Secpol & Linux CI Benchmarks |
|---|---|
| ![Emergency Clamp and CRC-32C Tamper](assets/03_emergency_clamp_tamper.png) | ![QNX 8.0 Architecture and CI Benchmarks](assets/04_qnx8_architecture_ci.png) |

## Why QNX OS 8.0 for Medical Robotics & ICU Supervision

Safety-critical surgical manipulators and ICU infusion pumps share a hard real-time fault-containment contract: a single drifting sensor should be isolated cleanly without interrupting ongoing therapy, while any multi-channel divergence, line occlusion, air-in-line bubble, timing overrun, or hardware E-Stop must zero actuators within one 1 ms control frame and commit a tamper-evident forensic record.

PulseMedQNX 8.0 structures that contract around native QNX OS 8.0 microkernel primitives:

| Subsystem | QNX OS 8.0 Mechanism | Purpose |
|---|---|---|
| **Deterministic Timing** | `SIGEV_PULSE_INIT` + `timer_create(CLOCK_MONOTONIC)` | Fixed 1 kHz control ticks (`[750, 1250] µs` windowed watchdog + `≤ 250 µs` WCET gate) |
| **Hard Preemption** | `ChannelCreate(_NTO_CHF_FIXED_PRIORITY \| _NTO_CHF_UNBLOCK)` | Priority-63 hardware E-Stop pulse preempts Priority-50 safety loop and Priority-20 telemetry UI |
| **Priority Inversion Control** | `SCHED_FIFO` + `PTHREAD_PRIO_INHERIT` | Explicitly avoids discontinued QNX 7.1 APS while preserving bounded priority inheritance on QNX 8.0 |
| **Zero-Copy Device Contract** | `resmgr_attach("/dev/pulsemed0")` + `devctl()` | Structured `DCMD_PULSEMED_SUBMIT_FRAME`, `GET_STATE`, `ACK_RECOVERY`, and `VERIFY_BLACKBOX` commands |
| **Least-Privilege Isolation** | `secpol_transition_type()` + `procmgr_ability()` | Drops `pathspace` and `spawn` after mounting `/dev/pulsemed0`; separates `pulsemed_super_t`, `pulsemed_sensor_t`, and `pulsemed_ui_t` |

## Safety Kernel Guarantees (IEC 62304 / ISO 13482 Inspired Architecture)

1. **Dual 3-Channel TMR Median Voter (`pm_tmr_vote_i32`):**
   - Evaluates 3 independent surgical tip-force channels (`±15.0 N` hard limit, `0.45 N` tolerance) and 3 independent ICU flow channels (`0–120 mL/h` limit, `1.5 mL/h` tolerance) using pure integer fixed-point arithmetic (`mN`, `µL/h`, `Pa`, `µL`).
   - Isolates single-channel drift/stuck faults into `DEGRADED_TMR` while maintaining uninterrupted output from the two agreeing channels.
   - Clamps immediately (`EMERGENCY_CLAMP`, `0 mN`, `0 mL/h`, valve closed) on dual-channel divergence, force overlimit, occlusion (`> 65 kPa`), air-in-line (`≥ 50 µL`), watchdog early/late tick, or WCET budget overrun (`> 250 µs`).
2. **Dual-Token Safe Recovery:**
   - Exits `EMERGENCY_CLAMP` or `FAULT_LOCKED` only after **5 consecutive fault-free frames** AND explicit operator confirmation (`PM_ACK_CONFIRM_MAGIC = 0x514E5838`, `"QNX8"`), transitioning safely into `ARMED` before re-activation.
3. **Zero-Heap Static Memory + Chained CRC-32C Flight Recorder:**
   - Entire supervisor (`pm_supervisor_t`) including a 4,096-entry static black-box ring buffer uses **zero `malloc`/`calloc`/`realloc`/`free` calls**, proven in Linux CI via linker interposition (`-Wl,--wrap=malloc`).
   - Every state transition and periodic checkpoint chains an **IEEE CRC-32C (`0x82F63B78`)** digest; flipping any single bit anywhere in the retained ring causes `pm_blackbox_verify()` to fail immediately.

## Measured CI Benchmarks (Linux x86_64)

Pinned from [GitHub Actions run `49123246622`](https://github.com/webinstudio-plugins/pulsemed-qnx8/actions/runs/49123246622) (`100,000` samples per control step after `2,000` warm-ups using `CLOCK_MONOTONIC`; static `pm_supervisor_t` = **`196,696` bytes** including `4,096`-record black-box ring; **`0` heap allocations** proven via `-Wl,--wrap=malloc`; **`64/64` ticks bit-exact C11↔JS parity**, final CRC-32C **`0x76d1cbe4`**):

| Operation | Compiler / Mode | p50 ns | p95 ns | p99 ns | Max ns |
|---|---|---:|---:|---:|---:|
| `nominal_1khz_step` | GCC 15 (`-O3`, `--wrap=malloc`) | **44** | 46 | **47** | 15,757 |
| `tmr_single_isolate_plus_crc` | GCC 15 (`-O3`, `--wrap=malloc`) | **507** | 526 | **547** | 15,338 |
| `emergency_clamp_trip_plus_crc` | GCC 15 (`-O3`, `--wrap=malloc`) | **509** | 528 | **542** | 13,794 |
| `blackbox_verify_256_crc32c` | GCC 15 (`-O3`, `--wrap=malloc`) | 114,307 | 121,095 | 127,828 | 155,822 |
| `nominal_1khz_step` | Clang 21.1.8 (`ASan+UBSan`) | **55** | 64 | **77** | 17,964 |
| `tmr_single_isolate_plus_crc` | Clang 21.1.8 (`ASan+UBSan`) | **262** | 363 | **458** | 23,002 |
| `emergency_clamp_trip_plus_crc` | Clang 21.1.8 (`ASan+UBSan`) | **261** | 352 | **403** | 24,554 |
| `blackbox_verify_256_crc32c` | Clang 21.1.8 (`ASan+UBSan`) | 50,622 | 57,809 | 61,589 | 87,312 |

## Honest Verification Scope

- **Verified Automatically in GitHub Actions (Linux x86_64):**
  - Strict C11 (`-std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion`) builds on **GCC** (with `-Wl,--wrap=malloc` zero-heap verification) and **Clang** (`-fsanitize=address,undefined` with leak detection).
  - Full 14-scenario safety test suite (`tests/test_safety_kernel.c`), 100,000-sample `CLOCK_MONOTONIC` latency histograms (`src/bench_and_trace.c`), and **64-tick bit-exact parity verification** (including final CRC-32C chain digest) between compiled C11 and the browser digital twin (`docs/lib/pulsemed-twin.mjs`).
- **Structural Verification Only (No QNX SDP Host Available):**
  - The native QNX OS 8.0 resource manager (`src/qnx8/pulsemed_resmgr.c`), security policy (`qnx8/pulsemed.secpol`), `qcc` Makefile (`qnx8/Makefile`), and `mkifs` buildfiles (`qnx8/pulsemed_x86_64.build`, `qnx8/pulsemed_aarch64le.build`) are audited structurally in CI. No QNX SDP 8.0 cross-compilation, QEMU boot, target hardware latency, or clinical regulatory certification is claimed.

## Reproduce Locally

```sh
# 1. Browser JS twin self-tests + QNX 8.0 structural audit
npm test

# 2. Linux C11 build, zero-heap proof, and 100k-sample benchmark + C11-to-JS parity
CC=gcc cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPM_ENABLE_HEAP_WRAP=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure --verbose
./build/bench_and_trace benchmarks/ci_gcc_results.json benchmarks/golden_trace.json "GCC"
node scripts/verify_all.mjs benchmarks/golden_trace.json
```

## Build for QNX OS 8.0 Target (with QNX SDP 8.0)

```sh
source ~/qnx800/qnxsdp-env.sh
cd qnx8
make ARCH=x86_64 ifs     # QEMU x86_64 bootable .ifs
make ARCH=aarch64le ifs  # Raspberry Pi 5 aarch64le bootable .ifs
```
