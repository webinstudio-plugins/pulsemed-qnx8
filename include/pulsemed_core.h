#ifndef PULSEMED_CORE_H
#define PULSEMED_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed safety thresholds (integer deterministic units, zero float ambiguity). */
#define PM_FORCE_LIMIT_MN          15000   /* +/- 15.000 N surgical tip force limit */
#define PM_FORCE_TMR_TOL_MN        450     /* 0.450 N max pairwise channel divergence */
#define PM_FLOW_LIMIT_ULH          120000  /* 120.000 mL/h max ICU infusion rate */
#define PM_FLOW_TMR_TOL_ULH        1500    /* 1.500 mL/h max pairwise flow divergence */
#define PM_PRESSURE_OCCLUSION_PA   65000   /* 65.0 kPa downstream occlusion ceiling */
#define PM_BUBBLE_LIMIT_UL         50      /* 50 uL optical air-in-line alarm */
#define PM_TICK_PERIOD_US          1000u   /* 1 kHz control loop period */
#define PM_WDG_MIN_DT_US           750u    /* Windowed watchdog early bound */
#define PM_WDG_MAX_DT_US           1250u   /* Windowed watchdog late bound */
#define PM_WCET_BUDGET_US          250u    /* Hard 250 us execution budget */
#define PM_RECOVERY_CLEAN_TICKS    5u      /* Required clean frames before re-arm */
#define PM_ACK_CONFIRM_MAGIC       0x514E5838u /* "QNX8" operator confirm token */

#define PM_BLACKBOX_CAPACITY       4096u   /* Power-of-two lock-free ring size */
#define PM_BLACKBOX_MASK           (PM_BLACKBOX_CAPACITY - 1u)

/* Supervisor state machine. */
typedef enum {
    PM_STATE_INIT            = 0,
    PM_STATE_ARMED           = 1,
    PM_STATE_ACTIVE          = 2,
    PM_STATE_DEGRADED_TMR    = 3,
    PM_STATE_EMERGENCY_CLAMP = 4,
    PM_STATE_FAULT_LOCKED    = 5
} pm_state_t;

/* Bitmask of active/latched safety faults. */
typedef enum {
    PM_FAULT_NONE              = 0u,
    PM_FAULT_FORCE_TMR_SINGLE  = 1u << 0,
    PM_FAULT_FORCE_TMR_MULTI   = 1u << 1,
    PM_FAULT_FORCE_OVERLIMIT   = 1u << 2,
    PM_FAULT_FLOW_TMR_SINGLE   = 1u << 3,
    PM_FAULT_FLOW_TMR_MULTI    = 1u << 4,
    PM_FAULT_FLOW_OVERLIMIT    = 1u << 5,
    PM_FAULT_OCCLUSION         = 1u << 6,
    PM_FAULT_AIR_IN_LINE       = 1u << 7,
    PM_FAULT_WDG_EARLY         = 1u << 8,
    PM_FAULT_WDG_LATE          = 1u << 9,
    PM_FAULT_WCET_OVERRUN      = 1u << 10,
    PM_FAULT_HW_ESTOP          = 1u << 11
} pm_fault_bits_t;

/* Black-box event kind. */
typedef enum {
    PM_EVT_BOOT          = 1,
    PM_EVT_STATE_CHANGE  = 2,
    PM_EVT_TMR_ISOLATE   = 3,
    PM_EVT_CLAMP_TRIP    = 4,
    PM_EVT_RECOVERY_ACK  = 5,
    PM_EVT_CHECKPOINT    = 6
} pm_event_kind_t;

/* Single 1 kHz sensor + timing frame delivered to the supervisor. */
typedef struct {
    uint64_t timestamp_us;
    uint32_t loop_exec_us;
    int32_t  force_mn[3];
    int32_t  flow_ulh[3];
    int32_t  pressure_pa;
    uint16_t bubble_ul;
    uint8_t  hw_estop_asserted;
    uint8_t  reserved;
} pm_sensor_frame_t;

/* Safe actuator command output generated every tick. */
typedef struct {
    int32_t  cmd_force_mn;
    int32_t  cmd_flow_ulh;
    uint8_t  clamp_engaged;
    uint8_t  valve_closed;
    uint8_t  force_healthy_mask;
    uint8_t  flow_healthy_mask;
} pm_actuator_cmd_t;

/* 48-byte tamper-evident black-box record chained by CRC-32C. */
typedef struct {
    uint32_t seq;
    uint32_t event_kind;
    uint64_t timestamp_us;
    uint32_t prev_state;
    uint32_t next_state;
    uint32_t fault_mask;
    int32_t  voted_force_mn;
    int32_t  voted_flow_ulh;
    uint32_t prev_crc32c;
    uint32_t chain_crc32c;
} pm_blackbox_entry_t;

/* TMR voter diagnostic result. */
typedef struct {
    int32_t voted_value;
    uint8_t healthy_mask;      /* bit 0..2: 1 = healthy, 0 = isolated */
    uint8_t isolated_channel;  /* 0..2 if single fault, 0xFF otherwise */
    uint8_t status;            /* 0 = all agree, 1 = single isolated, 2 = multi diverge */
    uint8_t pad;
} pm_tmr_result_t;

/* Complete static supervisor context (zero heap allocations). */
typedef struct {
    pm_state_t state;
    uint32_t   active_faults;
    uint32_t   latched_faults;
    uint64_t   tick_count;
    uint64_t   last_timestamp_us;
    uint8_t    has_prev_timestamp;
    uint8_t    force_healthy_mask;
    uint8_t    flow_healthy_mask;
    uint8_t    pad0;
    uint32_t   consecutive_clean_ticks;
    uint32_t   max_observed_exec_us;
    uint32_t   max_observed_jitter_us;
    uint32_t   clamp_trip_count;
    uint32_t   tmr_isolation_count;
    int32_t    last_voted_force_mn;
    int32_t    last_voted_flow_ulh;
    pm_actuator_cmd_t last_cmd;

    /* Bounded static lock-free black-box ring buffer. */
    uint32_t   bb_write_seq;
    uint32_t   bb_tail_crc32c;
    pm_blackbox_entry_t blackbox[PM_BLACKBOX_CAPACITY];
} pm_supervisor_t;

/* Pure CRC-32C (Castagnoli, polynomial 0x82F63B78). */
uint32_t pm_crc32c(uint32_t init_crc, const void *data, size_t len);

/* Deterministic 3-channel median voter with fault isolation. */
pm_tmr_result_t pm_tmr_vote_i32(int32_t a, int32_t b, int32_t c, int32_t tol);

/* Initialize supervisor into PM_STATE_INIT and emit boot black-box record. */
void pm_supervisor_init(pm_supervisor_t *sup, uint64_t boot_timestamp_us);

/* Transition INIT -> ARMED -> ACTIVE (fails if faults latched). */
bool pm_supervisor_arm(pm_supervisor_t *sup, uint64_t timestamp_us);
bool pm_supervisor_activate(pm_supervisor_t *sup, uint64_t timestamp_us);

/* Run one deterministic 1 kHz control-loop safety step. */
pm_actuator_cmd_t pm_supervisor_step(pm_supervisor_t *sup, const pm_sensor_frame_t *frame);

/* Explicit operator recovery from EMERGENCY_CLAMP or FAULT_LOCKED. */
bool pm_supervisor_ack_recovery(pm_supervisor_t *sup, uint32_t confirm_magic, uint64_t timestamp_us);

/* Verify intact CRC-32C chain across all retained records in the black-box ring. */
bool pm_blackbox_verify(const pm_supervisor_t *sup, uint32_t *out_verified_count);

/* Read black-box entry by logical index (0 = oldest retained, count-1 = newest). */
bool pm_blackbox_get(const pm_supervisor_t *sup, uint32_t logical_index, pm_blackbox_entry_t *out_entry);

/* Return number of retained entries currently stored in the ring (<= PM_BLACKBOX_CAPACITY). */
uint32_t pm_blackbox_count(const pm_supervisor_t *sup);

/* Human-readable state name. */
const char *pm_state_name(pm_state_t state);

#ifdef __cplusplus
}
#endif

#endif /* PULSEMED_CORE_H */
