#include "pulsemed_core.h"

#include <stdio.h>
#include <stdlib.h>

/* Linker interposition traps (enabled via -Wl,--wrap=malloc,... on Linux CI). */
#ifdef PM_WRAP_HEAP
static volatile unsigned long g_heap_calls = 0;
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
void  __real_free(void *p);

void *__wrap_malloc(size_t n) {
    g_heap_calls++;
    return __real_malloc(n);
}
void *__wrap_calloc(size_t n, size_t s) {
    g_heap_calls++;
    return __real_calloc(n, s);
}
void *__wrap_realloc(void *p, size_t n) {
    g_heap_calls++;
    return __real_realloc(p, n);
}
void __wrap_free(void *p) {
    if (p != NULL) g_heap_calls++;
    __real_free(p);
}
#endif

static int g_failures = 0;
static int g_checks = 0;

#define EXPECT(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        g_failures++; \
    } \
} while (0)

static pm_sensor_frame_t nominal_frame(uint64_t ts_us) {
    pm_sensor_frame_t f;
    f.timestamp_us = ts_us;
    f.loop_exec_us = 42u;
    f.force_mn[0] = 4200;
    f.force_mn[1] = 4240;
    f.force_mn[2] = 4180;
    f.flow_ulh[0] = 25000;
    f.flow_ulh[1] = 25200;
    f.flow_ulh[2] = 24900;
    f.pressure_pa = 18500;
    f.bubble_ul = 0u;
    f.hw_estop_asserted = 0u;
    f.reserved = 0u;
    return f;
}

static pm_supervisor_t g_sup;

static void boot_to_active(uint64_t t0) {
    pm_supervisor_init(&g_sup, t0);
    EXPECT(g_sup.state == PM_STATE_INIT, "boot state must be INIT");
    EXPECT(pm_supervisor_arm(&g_sup, t0 + 100u), "arm from INIT succeeds");
    EXPECT(pm_supervisor_activate(&g_sup, t0 + 200u), "activate from ARMED succeeds");
    EXPECT(g_sup.state == PM_STATE_ACTIVE, "state must be ACTIVE");
}

int main(void) {
#ifdef PM_WRAP_HEAP
    unsigned long heap_before = g_heap_calls;
#endif

    /* 1. Nominal 1 kHz operation */
    boot_to_active(1000u);
    for (uint64_t k = 1u; k <= 10u; ++k) {
        pm_sensor_frame_t f = nominal_frame(1000u + k * 1000u);
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_ACTIVE, "nominal stays ACTIVE");
        EXPECT(c.clamp_engaged == 0u && c.valve_closed == 0u, "actuators un-clamped");
        EXPECT(c.cmd_force_mn == 4200 && c.cmd_flow_ulh == 25000, "median matches");
        EXPECT(c.force_healthy_mask == 0x7u && c.flow_healthy_mask == 0x7u, "all 3 healthy");
    }

    /* 2. Single-channel force drift -> isolated, therapy continues in DEGRADED_TMR */
    {
        pm_sensor_frame_t f = nominal_frame(12000u);
        f.force_mn[2] = 9500; /* +5.3 N runaway on Ch.2 only */
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_DEGRADED_TMR, "single force drift enters DEGRADED_TMR");
        EXPECT(c.clamp_engaged == 0u && c.valve_closed == 0u, "no unnecessary clamp on single TMR");
        EXPECT(c.force_healthy_mask == 0x3u, "Ch.2 isolated");
        EXPECT(c.cmd_force_mn == 4220, "average of healthy Ch.0 & Ch.1");
    }

    /* 3. Clean ticks heal DEGRADED_TMR back to ACTIVE */
    for (uint64_t k = 1u; k <= PM_RECOVERY_CLEAN_TICKS; ++k) {
        pm_sensor_frame_t f = nominal_frame(12000u + k * 1000u);
        (void)pm_supervisor_step(&g_sup, &f);
    }
    EXPECT(g_sup.state == PM_STATE_ACTIVE, "transient single-channel clears to ACTIVE");

    /* 4. Single-channel infusion stuck-at-zero -> isolated */
    {
        pm_sensor_frame_t f = nominal_frame(18000u);
        f.flow_ulh[0] = 0;
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_DEGRADED_TMR, "single flow fault enters DEGRADED_TMR");
        EXPECT(c.flow_healthy_mask == 0x6u, "Ch.0 isolated");
        EXPECT(c.cmd_flow_ulh == 25050, "average of Ch.1 & Ch.2");
    }

    /* 5. Dual-channel force divergence -> immediate EMERGENCY_CLAMP */
    {
        pm_sensor_frame_t f = nominal_frame(19000u);
        f.force_mn[0] = 2000;
        f.force_mn[1] = 4500;
        f.force_mn[2] = 8900;
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP, "dual divergence clamps immediately");
        EXPECT(c.clamp_engaged == 1u && c.valve_closed == 1u, "fail-closed output");
        EXPECT(c.cmd_force_mn == 0 && c.cmd_flow_ulh == 0, "zero force and zero flow");
        EXPECT((g_sup.active_faults & PM_FAULT_FORCE_TMR_MULTI) != 0u, "multi fault bit set");
    }

    /* 6. Recovery rejected while clean ticks < 5 or wrong magic */
    EXPECT(!pm_supervisor_ack_recovery(&g_sup, 0xDEADBEEFu, 19500u), "bad magic rejected");
    EXPECT(!pm_supervisor_ack_recovery(&g_sup, PM_ACK_CONFIRM_MAGIC, 19600u), "0 clean ticks rejected");
    for (uint64_t k = 1u; k <= PM_RECOVERY_CLEAN_TICKS; ++k) {
        pm_sensor_frame_t f = nominal_frame(19000u + k * 1000u);
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP, "stays clamped until ack");
        EXPECT(c.clamp_engaged == 1u, "still clamped");
    }
    EXPECT(pm_supervisor_ack_recovery(&g_sup, PM_ACK_CONFIRM_MAGIC, 24100u), "valid recovery succeeds");
    EXPECT(g_sup.state == PM_STATE_ARMED, "recovers to ARMED");
    EXPECT(pm_supervisor_activate(&g_sup, 24200u), "re-activates cleanly");

    /* 7. Force overlimit (> 15.0 N) */
    {
        pm_sensor_frame_t f = nominal_frame(25000u);
        f.force_mn[0] = 16500; f.force_mn[1] = 16400; f.force_mn[2] = 16550;
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP && c.clamp_engaged == 1u, "force overlimit clamps");
        EXPECT((g_sup.active_faults & PM_FAULT_FORCE_OVERLIMIT) != 0u, "force overlimit bit");
    }

    /* 8. Occlusion spike (> 65 kPa) */
    boot_to_active(1000u);
    {
        pm_sensor_frame_t f = nominal_frame(2000u);
        (void)pm_supervisor_step(&g_sup, &f);
        f.timestamp_us = 3000u;
        f.pressure_pa = 72000;
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP && c.valve_closed == 1u, "occlusion clamps");
        EXPECT((g_sup.active_faults & PM_FAULT_OCCLUSION) != 0u, "occlusion fault bit");
    }

    /* 9. Air-in-line bubble (>= 50 uL) */
    boot_to_active(1000u);
    {
        pm_sensor_frame_t f = nominal_frame(2000u);
        (void)pm_supervisor_step(&g_sup, &f);
        f.timestamp_us = 3000u;
        f.bubble_ul = 65u;
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP && c.valve_closed == 1u, "bubble clamps");
        EXPECT((g_sup.active_faults & PM_FAULT_AIR_IN_LINE) != 0u, "air-in-line bit");
    }

    /* 10. Windowed watchdog late tick & early tick */
    boot_to_active(1000u);
    {
        pm_sensor_frame_t f = nominal_frame(2000u);
        (void)pm_supervisor_step(&g_sup, &f);
        f.timestamp_us = 3450u; /* dt = 1450 us > 1250 us */
        (void)pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP, "late watchdog clamps");
        EXPECT((g_sup.active_faults & PM_FAULT_WDG_LATE) != 0u, "wdg late bit");
    }
    boot_to_active(1000u);
    {
        pm_sensor_frame_t f = nominal_frame(2000u);
        (void)pm_supervisor_step(&g_sup, &f);
        f.timestamp_us = 2500u; /* dt = 500 us < 750 us */
        (void)pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP, "early watchdog clamps");
        EXPECT((g_sup.active_faults & PM_FAULT_WDG_EARLY) != 0u, "wdg early bit");
    }

    /* 11. WCET budget overrun (> 250 us) */
    boot_to_active(1000u);
    {
        pm_sensor_frame_t f = nominal_frame(2000u);
        f.loop_exec_us = 310u;
        (void)pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_EMERGENCY_CLAMP, "WCET overrun clamps");
        EXPECT((g_sup.active_faults & PM_FAULT_WCET_OVERRUN) != 0u, "wcet bit");
    }

    /* 12. Hardware E-Stop -> FAULT_LOCKED */
    boot_to_active(1000u);
    {
        pm_sensor_frame_t f = nominal_frame(2000u);
        f.hw_estop_asserted = 1u;
        pm_actuator_cmd_t c = pm_supervisor_step(&g_sup, &f);
        EXPECT(g_sup.state == PM_STATE_FAULT_LOCKED && c.clamp_engaged == 1u, "E-Stop locks");
        EXPECT((g_sup.active_faults & PM_FAULT_HW_ESTOP) != 0u, "estop bit");
    }

    /* 13. Black-box ring wrap-around (> 4096 events) + CRC-32C tamper detection */
    boot_to_active(1000u);
    uint64_t ts = 2000u;
    for (uint32_t i = 0u; i < 4600u; ++i) {
        pm_sensor_frame_t f = nominal_frame(ts);
        if ((i & 1u) == 0u) {
            f.force_mn[2] = 9000; /* Toggle DEGRADED_TMR -> ACTIVE to generate > 4096 events */
            (void)pm_supervisor_step(&g_sup, &f);
            ts += 1000u;
            for (uint32_t c = 0u; c < PM_RECOVERY_CLEAN_TICKS; ++c) {
                pm_sensor_frame_t clean = nominal_frame(ts);
                (void)pm_supervisor_step(&g_sup, &clean);
                ts += 1000u;
            }
        }
    }
    uint32_t verified = 0u;
    EXPECT(pm_blackbox_count(&g_sup) == PM_BLACKBOX_CAPACITY, "ring saturated at 4096");
    EXPECT(pm_blackbox_verify(&g_sup, &verified) && verified == PM_BLACKBOX_CAPACITY,
           "full wrapped CRC-32C chain passes");
    /* Flip 1 bit in an older record and prove tamper detection catches it. */
    g_sup.blackbox[123u].voted_force_mn ^= 1;
    EXPECT(!pm_blackbox_verify(&g_sup, &verified), "1-bit black-box tamper caught");

#ifdef PM_WRAP_HEAP
    unsigned long heap_after = g_heap_calls;
    EXPECT(heap_after == heap_before, "ZERO dynamic heap calls during all safety tests");
#endif

    printf("PulseMedQNX C11 Safety Kernel Tests: %d checks, %d failures.\n", g_checks, g_failures);
    return (g_failures == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
