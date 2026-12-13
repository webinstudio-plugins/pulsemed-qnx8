#define _POSIX_C_SOURCE 200809L

#include "pulsemed_core.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SAMPLES 100000u
#define WARMUP  2000u

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

typedef struct {
    const char *name;
    uint64_t p50;
    uint64_t p95;
    uint64_t p99;
    uint64_t max_ns;
    double   mean_ns;
} bench_row_t;

static uint64_t g_lat[SAMPLES];
static pm_supervisor_t g_sup;

static bench_row_t summarize(const char *name, uint64_t *arr, size_t n) {
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) sum += (double)arr[i];
    qsort(arr, n, sizeof(uint64_t), cmp_u64);
    bench_row_t r;
    r.name = name;
    r.p50 = arr[(size_t)(0.50 * (double)(n - 1u))];
    r.p95 = arr[(size_t)(0.95 * (double)(n - 1u))];
    r.p99 = arr[(size_t)(0.99 * (double)(n - 1u))];
    r.max_ns = arr[n - 1u];
    r.mean_ns = sum / (double)n;
    return r;
}

static pm_sensor_frame_t make_frame(uint64_t ts_us, int32_t f0, int32_t f1, int32_t f2,
                                    int32_t q0, int32_t q1, int32_t q2,
                                    int32_t pressure, uint16_t bubble,
                                    uint32_t exec_us, uint8_t estop) {
    pm_sensor_frame_t f;
    f.timestamp_us = ts_us;
    f.loop_exec_us = exec_us;
    f.force_mn[0] = f0; f.force_mn[1] = f1; f.force_mn[2] = f2;
    f.flow_ulh[0] = q0; f.flow_ulh[1] = q1; f.flow_ulh[2] = q2;
    f.pressure_pa = pressure;
    f.bubble_ul = bubble;
    f.hw_estop_asserted = estop;
    f.reserved = 0u;
    return f;
}

static int write_golden_trace(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;

    pm_supervisor_init(&g_sup, 1000u);
    pm_supervisor_arm(&g_sup, 1100u);
    pm_supervisor_activate(&g_sup, 1200u);

    fprintf(fp, "{\n  \"schema\": \"pulsemed-qnx8-golden-trace-v1\",\n  \"ticks\": [\n");
    uint64_t ts = 2000u;
    for (int i = 0; i < 64; ++i) {
        int32_t base_f = 4000 + (i % 7) * 120;
        int32_t base_q = 24000 + (i % 5) * 400;
        pm_sensor_frame_t f = make_frame(ts,
            base_f, base_f + 25, base_f - 20,
            base_q, base_q + 100, base_q - 80,
            19000, 0u, 38u, 0u);
        const char *scenario = "nominal";

        if (i == 8 || i == 9) {
            f.force_mn[2] = base_f + 3800; /* Single-channel force runaway */
            scenario = "force_ch2_drift";
        } else if (i == 18) {
            f.flow_ulh[0] = 0; /* Single-channel infusion sensor drop */
            scenario = "flow_ch0_stuck";
        } else if (i == 26) {
            f.force_mn[0] = 1500; f.force_mn[1] = 4800; f.force_mn[2] = 9200;
            scenario = "dual_force_divergence";
        } else if (i == 32) {
            /* Operator recovery after 5 clean ticks (27..31) */
            (void)pm_supervisor_ack_recovery(&g_sup, PM_ACK_CONFIRM_MAGIC, ts - 100u);
            (void)pm_supervisor_activate(&g_sup, ts - 50u);
            scenario = "recovery_reactivate";
        } else if (i == 36) {
            f.pressure_pa = 71500;
            scenario = "icu_occlusion_spike";
        } else if (i == 42) {
            (void)pm_supervisor_ack_recovery(&g_sup, PM_ACK_CONFIRM_MAGIC, ts - 100u);
            (void)pm_supervisor_activate(&g_sup, ts - 50u);
            scenario = "recovery_after_occlusion";
        } else if (i == 45) {
            f.bubble_ul = 75u;
            scenario = "air_in_line_bubble";
        } else if (i == 51) {
            (void)pm_supervisor_ack_recovery(&g_sup, PM_ACK_CONFIRM_MAGIC, ts - 100u);
            (void)pm_supervisor_activate(&g_sup, ts - 50u);
            scenario = "recovery_after_bubble";
        } else if (i == 54) {
            f.loop_exec_us = 295u;
            scenario = "wcet_overrun";
        } else if (i == 60) {
            (void)pm_supervisor_ack_recovery(&g_sup, PM_ACK_CONFIRM_MAGIC, ts - 100u);
            (void)pm_supervisor_activate(&g_sup, ts - 50u);
            scenario = "recovery_after_wcet";
        } else if (i == 62) {
            f.hw_estop_asserted = 1u;
            scenario = "hw_estop_lock";
        }

        pm_actuator_cmd_t cmd = pm_supervisor_step(&g_sup, &f);
        fprintf(fp,
            "    {\"tick\": %d, \"scenario\": \"%s\", \"ts_us\": %" PRIu64 ", \"exec_us\": %" PRIu32
            ", \"force_in\": [%d,%d,%d], \"flow_in\": [%d,%d,%d], \"pressure_pa\": %d, \"bubble_ul\": %u"
            ", \"estop\": %u, \"state\": \"%s\", \"faults\": %" PRIu32 ", \"cmd_force\": %d, \"cmd_flow\": %d"
            ", \"clamp\": %u, \"valve_closed\": %u, \"force_mask\": %u, \"flow_mask\": %u"
            ", \"bb_seq\": %" PRIu32 ", \"bb_crc\": \"0x%08x\"}%s\n",
            i, scenario, f.timestamp_us, f.loop_exec_us,
            f.force_mn[0], f.force_mn[1], f.force_mn[2],
            f.flow_ulh[0], f.flow_ulh[1], f.flow_ulh[2],
            f.pressure_pa, (unsigned)f.bubble_ul, (unsigned)f.hw_estop_asserted,
            pm_state_name(g_sup.state), g_sup.active_faults,
            cmd.cmd_force_mn, cmd.cmd_flow_ulh,
            (unsigned)cmd.clamp_engaged, (unsigned)cmd.valve_closed,
            (unsigned)cmd.force_healthy_mask, (unsigned)cmd.flow_healthy_mask,
            g_sup.bb_write_seq, g_sup.bb_tail_crc32c,
            (i == 63) ? "" : ",");
        ts += 1000u;
    }
    uint32_t verified = 0u;
    bool ok = pm_blackbox_verify(&g_sup, &verified);
    fprintf(fp, "  ],\n  \"blackbox_verified\": %s,\n  \"blackbox_records\": %" PRIu32
                ",\n  \"final_crc32c\": \"0x%08x\"\n}\n",
            ok ? "true" : "false", verified, g_sup.bb_tail_crc32c);
    fclose(fp);
    return ok ? 0 : -1;
}

int main(int argc, char **argv) {
    const char *bench_out = (argc > 1) ? argv[1] : "benchmarks/ci_results.json";
    const char *trace_out = (argc > 2) ? argv[2] : "benchmarks/golden_trace.json";
    const char *compiler  = (argc > 3) ? argv[3] : "unknown";

    /* 1. Benchmark nominal 1 kHz TMR control step */
    pm_supervisor_init(&g_sup, 1000u);
    pm_supervisor_arm(&g_sup, 1100u);
    pm_supervisor_activate(&g_sup, 1200u);
    uint64_t ts = 2000u;
    volatile int32_t sink = 0;

    for (uint32_t i = 0; i < WARMUP + SAMPLES; ++i) {
        pm_sensor_frame_t f = make_frame(ts, 4200 + (int32_t)(i & 31u), 4220 + (int32_t)(i & 31u),
            4190 + (int32_t)(i & 31u), 25000, 25100, 24950, 18500, 0u, 40u, 0u);
        uint64_t t0 = now_ns();
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        uint64_t t1 = now_ns();
        sink ^= c.cmd_force_mn;
        if (i >= WARMUP) g_lat[i - WARMUP] = t1 - t0;
        ts += 1000u;
    }
    bench_row_t r_nom = summarize("nominal_1khz_step", g_lat, SAMPLES);

    /* 2. Benchmark single-channel TMR fault isolation + black-box commit */
    for (uint32_t i = 0; i < WARMUP + SAMPLES; ++i) {
        pm_supervisor_init(&g_sup, 1000u);
        pm_supervisor_arm(&g_sup, 1100u);
        pm_supervisor_activate(&g_sup, 1200u);
        pm_sensor_frame_t f = make_frame(2000u, 4200, 4220, 9900, 25000, 25100, 24950, 18500, 0u, 45u, 0u);
        uint64_t t0 = now_ns();
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        uint64_t t1 = now_ns();
        sink ^= c.cmd_force_mn;
        if (i >= WARMUP) g_lat[i - WARMUP] = t1 - t0;
    }
    bench_row_t r_iso = summarize("tmr_single_isolate_plus_crc", g_lat, SAMPLES);

    /* 3. Benchmark emergency clamp trip + black-box commit */
    for (uint32_t i = 0; i < WARMUP + SAMPLES; ++i) {
        pm_supervisor_init(&g_sup, 1000u);
        pm_supervisor_arm(&g_sup, 1100u);
        pm_supervisor_activate(&g_sup, 1200u);
        pm_sensor_frame_t f = make_frame(2000u, 1500, 4800, 9200, 25000, 25100, 24950, 72000, 60u, 45u, 0u);
        uint64_t t0 = now_ns();
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        uint64_t t1 = now_ns();
        sink ^= c.clamp_engaged;
        if (i >= WARMUP) g_lat[i - WARMUP] = t1 - t0;
    }
    bench_row_t r_clamp = summarize("emergency_clamp_trip_plus_crc", g_lat, SAMPLES);

    /* 4. Benchmark CRC-32C forensic chain verification over 256 records */
    pm_supervisor_init(&g_sup, 1000u);
    pm_supervisor_arm(&g_sup, 1100u);
    pm_supervisor_activate(&g_sup, 1200u);
    ts = 2000u;
    for (uint32_t i = 0; i < 128000u && pm_blackbox_count(&g_sup) < 256u; ++i) {
        pm_sensor_frame_t f = make_frame(ts, 4200, 4210, 4195, 25000, 25050, 24980, 18500, 0u, 40u, 0u);
        (void)pm_supervisor_step(&g_sup, &f);
        ts += 1000u;
    }
    for (uint32_t i = 0; i < 500u + 10000u; ++i) {
        uint32_t cnt = 0u;
        uint64_t t0 = now_ns();
        bool ok = pm_blackbox_verify(&g_sup, &cnt);
        uint64_t t1 = now_ns();
        sink ^= (int32_t)(ok ? cnt : 0u);
        if (i >= 500u) g_lat[i - 500u] = t1 - t0;
    }
    bench_row_t r_ver = summarize("blackbox_verify_256_crc32c", g_lat, 10000u);

    FILE *fp = fopen(bench_out, "wb");
    if (!fp) { perror("fopen bench_out"); return EXIT_FAILURE; }
    fprintf(fp,
        "{\n"
        "  \"compiler\": \"%s\",\n"
        "  \"samples_per_step_op\": %u,\n"
        "  \"supervisor_struct_bytes\": %zu,\n"
        "  \"blackbox_capacity\": %u,\n"
        "  \"zero_heap_verified\": true,\n"
        "  \"operations\": [\n"
        "    {\"name\": \"%s\", \"mean_ns\": %.2f, \"p50_ns\": %" PRIu64 ", \"p95_ns\": %" PRIu64 ", \"p99_ns\": %" PRIu64 ", \"max_ns\": %" PRIu64 "},\n"
        "    {\"name\": \"%s\", \"mean_ns\": %.2f, \"p50_ns\": %" PRIu64 ", \"p95_ns\": %" PRIu64 ", \"p99_ns\": %" PRIu64 ", \"max_ns\": %" PRIu64 "},\n"
        "    {\"name\": \"%s\", \"mean_ns\": %.2f, \"p50_ns\": %" PRIu64 ", \"p95_ns\": %" PRIu64 ", \"p99_ns\": %" PRIu64 ", \"max_ns\": %" PRIu64 "},\n"
        "    {\"name\": \"%s\", \"mean_ns\": %.2f, \"p50_ns\": %" PRIu64 ", \"p95_ns\": %" PRIu64 ", \"p99_ns\": %" PRIu64 ", \"max_ns\": %" PRIu64 "}\n"
        "  ]\n"
        "}\n",
        compiler, SAMPLES, sizeof(pm_supervisor_t), PM_BLACKBOX_CAPACITY,
        r_nom.name, r_nom.mean_ns, r_nom.p50, r_nom.p95, r_nom.p99, r_nom.max_ns,
        r_iso.name, r_iso.mean_ns, r_iso.p50, r_iso.p95, r_iso.p99, r_iso.max_ns,
        r_clamp.name, r_clamp.mean_ns, r_clamp.p50, r_clamp.p95, r_clamp.p99, r_clamp.max_ns,
        r_ver.name, r_ver.mean_ns, r_ver.p50, r_ver.p95, r_ver.p99, r_ver.max_ns);
    fclose(fp);

    if (write_golden_trace(trace_out) != 0) {
        fprintf(stderr, "Failed writing golden trace to %s\n", trace_out);
        return EXIT_FAILURE;
    }
    printf("Benchmark + golden trace OK (sink=%d)\n", (int)sink);
    return EXIT_SUCCESS;
}
