#include "pulsemed_core.h"

#include <string.h>

static int64_t pm_abs_diff_i32(int32_t x, int32_t y) {
    int64_t d = (int64_t)x - (int64_t)y;
    return (d < 0) ? -d : d;
}

static int32_t pm_median3_i32(int32_t a, int32_t b, int32_t c) {
    if (a > b) { int32_t t = a; a = b; b = t; }
    if (b > c) { int32_t t = b; b = c; c = t; }
    if (a > b) { int32_t t = a; a = b; b = t; }
    return b;
}

uint32_t pm_crc32c(uint32_t init_crc, const void *data, size_t len) {
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = ~init_crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)bytes[i];
        for (unsigned bit = 0; bit < 8u; ++bit) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1u) ^ (0x82F63B78u & mask);
        }
    }
    return ~crc;
}

static uint32_t pm_hash_entry_fields(const pm_blackbox_entry_t *e) {
    /* Deterministic little-endian serialization independent of struct padding. */
    uint8_t buf[40];
    uint32_t u32s[10];
    u32s[0] = e->seq;
    u32s[1] = e->event_kind;
    u32s[2] = (uint32_t)(e->timestamp_us & 0xFFFFFFFFu);
    u32s[3] = (uint32_t)(e->timestamp_us >> 32u);
    u32s[4] = e->prev_state;
    u32s[5] = e->next_state;
    u32s[6] = e->fault_mask;
    u32s[7] = (uint32_t)e->voted_force_mn;
    u32s[8] = (uint32_t)e->voted_flow_ulh;
    u32s[9] = e->prev_crc32c;
    for (size_t i = 0; i < 10u; ++i) {
        buf[i * 4u + 0u] = (uint8_t)(u32s[i] & 0xFFu);
        buf[i * 4u + 1u] = (uint8_t)((u32s[i] >> 8u) & 0xFFu);
        buf[i * 4u + 2u] = (uint8_t)((u32s[i] >> 16u) & 0xFFu);
        buf[i * 4u + 3u] = (uint8_t)((u32s[i] >> 24u) & 0xFFu);
    }
    return pm_crc32c(e->prev_crc32c, buf, sizeof(buf));
}

static void pm_blackbox_append(pm_supervisor_t *sup,
                               pm_event_kind_t kind,
                               uint64_t timestamp_us,
                               pm_state_t prev_state,
                               pm_state_t next_state,
                               uint32_t fault_mask,
                               int32_t voted_force_mn,
                               int32_t voted_flow_ulh) {
    uint32_t seq = sup->bb_write_seq;
    pm_blackbox_entry_t *slot = &sup->blackbox[seq & PM_BLACKBOX_MASK];
    slot->seq = seq;
    slot->event_kind = (uint32_t)kind;
    slot->timestamp_us = timestamp_us;
    slot->prev_state = (uint32_t)prev_state;
    slot->next_state = (uint32_t)next_state;
    slot->fault_mask = fault_mask;
    slot->voted_force_mn = voted_force_mn;
    slot->voted_flow_ulh = voted_flow_ulh;
    slot->prev_crc32c = sup->bb_tail_crc32c;
    slot->chain_crc32c = pm_hash_entry_fields(slot);

    sup->bb_tail_crc32c = slot->chain_crc32c;
    sup->bb_write_seq = seq + 1u;
}

pm_tmr_result_t pm_tmr_vote_i32(int32_t a, int32_t b, int32_t c, int32_t tol) {
    pm_tmr_result_t res;
    res.pad = 0u;
    int64_t limit = (int64_t)tol;
    bool ab = pm_abs_diff_i32(a, b) <= limit;
    bool bc = pm_abs_diff_i32(b, c) <= limit;
    bool ac = pm_abs_diff_i32(a, c) <= limit;

    if (ab && bc && ac) {
        res.voted_value = pm_median3_i32(a, b, c);
        res.healthy_mask = 0x7u;
        res.isolated_channel = 0xFFu;
        res.status = 0u;
        return res;
    }

    /* Exactly two channels agree -> isolate the outlier and average the agreeing pair. */
    if (ab && !bc && !ac) {
        res.voted_value = (int32_t)(((int64_t)a + (int64_t)b) / 2);
        res.healthy_mask = 0x3u; /* ch 0, 1 */
        res.isolated_channel = 2u;
        res.status = 1u;
        return res;
    }
    if (bc && !ab && !ac) {
        res.voted_value = (int32_t)(((int64_t)b + (int64_t)c) / 2);
        res.healthy_mask = 0x6u; /* ch 1, 2 */
        res.isolated_channel = 0u;
        res.status = 1u;
        return res;
    }
    if (ac && !ab && !bc) {
        res.voted_value = (int32_t)(((int64_t)a + (int64_t)c) / 2);
        res.healthy_mask = 0x5u; /* ch 0, 2 */
        res.isolated_channel = 1u;
        res.status = 1u;
        return res;
    }

    /* Two pairs agree (e.g. spread across 2*tol) -> isolate farthest channel from median. */
    if (ab || bc || ac) {
        int32_t med = pm_median3_i32(a, b, c);
        int64_t da = pm_abs_diff_i32(a, med);
        int64_t db = pm_abs_diff_i32(b, med);
        int64_t dc = pm_abs_diff_i32(c, med);
        res.voted_value = med;
        res.status = 1u;
        if (da >= db && da >= dc) {
            res.healthy_mask = 0x6u;
            res.isolated_channel = 0u;
        } else if (db >= da && db >= dc) {
            res.healthy_mask = 0x5u;
            res.isolated_channel = 1u;
        } else {
            res.healthy_mask = 0x3u;
            res.isolated_channel = 2u;
        }
        return res;
    }

    /* Zero agreeing pairs -> multi-channel divergence fault. */
    res.voted_value = pm_median3_i32(a, b, c);
    res.healthy_mask = 0x0u;
    res.isolated_channel = 0xFFu;
    res.status = 2u;
    return res;
}

void pm_supervisor_init(pm_supervisor_t *sup, uint64_t boot_timestamp_us) {
    memset(sup, 0, sizeof(*sup));
    sup->state = PM_STATE_INIT;
    sup->force_healthy_mask = 0x7u;
    sup->flow_healthy_mask = 0x7u;
    sup->last_cmd.clamp_engaged = 1u;
    sup->last_cmd.valve_closed = 1u;
    sup->last_cmd.force_healthy_mask = 0x7u;
    sup->last_cmd.flow_healthy_mask = 0x7u;
    sup->bb_tail_crc32c = 0x1A2B3C4Du; /* Fixed boot seed */
    pm_blackbox_append(sup, PM_EVT_BOOT, boot_timestamp_us,
                       PM_STATE_INIT, PM_STATE_INIT, PM_FAULT_NONE, 0, 0);
}

bool pm_supervisor_arm(pm_supervisor_t *sup, uint64_t timestamp_us) {
    if (sup->state != PM_STATE_INIT || sup->latched_faults != PM_FAULT_NONE) {
        return false;
    }
    pm_state_t prev = sup->state;
    sup->state = PM_STATE_ARMED;
    pm_blackbox_append(sup, PM_EVT_STATE_CHANGE, timestamp_us,
                       prev, sup->state, sup->active_faults, 0, 0);
    return true;
}

bool pm_supervisor_activate(pm_supervisor_t *sup, uint64_t timestamp_us) {
    if (sup->state != PM_STATE_ARMED || sup->latched_faults != PM_FAULT_NONE) {
        return false;
    }
    pm_state_t prev = sup->state;
    sup->state = PM_STATE_ACTIVE;
    sup->last_cmd.clamp_engaged = 0u;
    sup->last_cmd.valve_closed = 0u;
    pm_blackbox_append(sup, PM_EVT_STATE_CHANGE, timestamp_us,
                       prev, sup->state, sup->active_faults, 0, 0);
    return true;
}

pm_actuator_cmd_t pm_supervisor_step(pm_supervisor_t *sup, const pm_sensor_frame_t *frame) {
    pm_state_t prev_state = sup->state;
    uint32_t faults = PM_FAULT_NONE;

    /* 1. Windowed monotonic watchdog + WCET execution budget check. */
    if (sup->has_prev_timestamp) {
        if (frame->timestamp_us <= sup->last_timestamp_us) {
            faults |= PM_FAULT_WDG_EARLY;
        } else {
            uint64_t dt = frame->timestamp_us - sup->last_timestamp_us;
            uint32_t jitter = (dt >= PM_TICK_PERIOD_US)
                                  ? (uint32_t)(dt - PM_TICK_PERIOD_US)
                                  : (uint32_t)(PM_TICK_PERIOD_US - dt);
            if (jitter > sup->max_observed_jitter_us) {
                sup->max_observed_jitter_us = jitter;
            }
            if (dt < PM_WDG_MIN_DT_US) {
                faults |= PM_FAULT_WDG_EARLY;
            } else if (dt > PM_WDG_MAX_DT_US) {
                faults |= PM_FAULT_WDG_LATE;
            }
        }
    }
    sup->last_timestamp_us = frame->timestamp_us;
    sup->has_prev_timestamp = 1u;

    if (frame->loop_exec_us > sup->max_observed_exec_us) {
        sup->max_observed_exec_us = frame->loop_exec_us;
    }
    if (frame->loop_exec_us > PM_WCET_BUDGET_US) {
        faults |= PM_FAULT_WCET_OVERRUN;
    }

    /* 2. Hardware E-Stop line check. */
    if (frame->hw_estop_asserted != 0u) {
        faults |= PM_FAULT_HW_ESTOP;
    }

    /* 3. Dual 3-channel TMR voting (surgical force + ICU infusion flow). */
    pm_tmr_result_t force_tmr = pm_tmr_vote_i32(
        frame->force_mn[0], frame->force_mn[1], frame->force_mn[2], PM_FORCE_TMR_TOL_MN);
    pm_tmr_result_t flow_tmr = pm_tmr_vote_i32(
        frame->flow_ulh[0], frame->flow_ulh[1], frame->flow_ulh[2], PM_FLOW_TMR_TOL_ULH);

    sup->force_healthy_mask = force_tmr.healthy_mask;
    sup->flow_healthy_mask = flow_tmr.healthy_mask;
    sup->last_voted_force_mn = force_tmr.voted_value;
    sup->last_voted_flow_ulh = flow_tmr.voted_value;

    if (force_tmr.status == 1u) {
        faults |= PM_FAULT_FORCE_TMR_SINGLE;
    } else if (force_tmr.status == 2u) {
        faults |= PM_FAULT_FORCE_TMR_MULTI;
    }

    if (flow_tmr.status == 1u) {
        faults |= PM_FAULT_FLOW_TMR_SINGLE;
    } else if (flow_tmr.status == 2u) {
        faults |= PM_FAULT_FLOW_TMR_MULTI;
    }

    /* 4. Hard physiological & clinical safety envelope checks. */
    if (force_tmr.voted_value > PM_FORCE_LIMIT_MN || force_tmr.voted_value < -PM_FORCE_LIMIT_MN) {
        faults |= PM_FAULT_FORCE_OVERLIMIT;
    }
    if (flow_tmr.voted_value < 0 || flow_tmr.voted_value > PM_FLOW_LIMIT_ULH) {
        faults |= PM_FAULT_FLOW_OVERLIMIT;
    }
    if (frame->pressure_pa > PM_PRESSURE_OCCLUSION_PA) {
        faults |= PM_FAULT_OCCLUSION;
    }
    if (frame->bubble_ul >= PM_BUBBLE_LIMIT_UL) {
        faults |= PM_FAULT_AIR_IN_LINE;
    }

    sup->active_faults = faults;
    sup->latched_faults |= faults;
    sup->tick_count++;

    const uint32_t critical_mask =
        PM_FAULT_FORCE_TMR_MULTI | PM_FAULT_FORCE_OVERLIMIT |
        PM_FAULT_FLOW_TMR_MULTI | PM_FAULT_FLOW_OVERLIMIT |
        PM_FAULT_OCCLUSION | PM_FAULT_AIR_IN_LINE |
        PM_FAULT_WDG_EARLY | PM_FAULT_WDG_LATE | PM_FAULT_WCET_OVERRUN;
    const uint32_t single_tmr_mask = PM_FAULT_FORCE_TMR_SINGLE | PM_FAULT_FLOW_TMR_SINGLE;

    if (faults == PM_FAULT_NONE) {
        sup->consecutive_clean_ticks++;
    } else {
        sup->consecutive_clean_ticks = 0u;
    }

    /* 5. Deterministic fail-safe state transitions. */
    if ((faults & PM_FAULT_HW_ESTOP) != 0u) {
        sup->state = PM_STATE_FAULT_LOCKED;
    } else if (sup->state == PM_STATE_FAULT_LOCKED) {
        /* Remain locked until explicit dual-token recovery after clean ticks. */
    } else if ((faults & critical_mask) != 0u) {
        sup->state = PM_STATE_EMERGENCY_CLAMP;
    } else if (sup->state == PM_STATE_EMERGENCY_CLAMP) {
        /* Remain clamped until explicit operator recovery acknowledgement. */
    } else if ((faults & single_tmr_mask) != 0u) {
        if (sup->state == PM_STATE_ACTIVE || sup->state == PM_STATE_DEGRADED_TMR) {
            sup->state = PM_STATE_DEGRADED_TMR;
        }
    } else if (sup->state == PM_STATE_DEGRADED_TMR && sup->consecutive_clean_ticks >= PM_RECOVERY_CLEAN_TICKS) {
        /* Single-channel transient resolved cleanly -> return to nominal ACTIVE. */
        sup->state = PM_STATE_ACTIVE;
    }

    /* 6. Safe output generation: fail-closed in INIT, ARMED, CLAMP, and LOCKED. */
    pm_actuator_cmd_t cmd;
    cmd.force_healthy_mask = force_tmr.healthy_mask;
    cmd.flow_healthy_mask = flow_tmr.healthy_mask;
    if (sup->state == PM_STATE_ACTIVE || sup->state == PM_STATE_DEGRADED_TMR) {
        cmd.cmd_force_mn = force_tmr.voted_value;
        cmd.cmd_flow_ulh = flow_tmr.voted_value;
        cmd.clamp_engaged = 0u;
        cmd.valve_closed = 0u;
    } else {
        cmd.cmd_force_mn = 0;
        cmd.cmd_flow_ulh = 0;
        cmd.clamp_engaged = 1u;
        cmd.valve_closed = 1u;
    }
    sup->last_cmd = cmd;

    /* 7. Tamper-evident black-box recording on state/fault transitions or checkpoints. */
    if (sup->state != prev_state) {
        pm_event_kind_t evt = PM_EVT_STATE_CHANGE;
        if (sup->state == PM_STATE_EMERGENCY_CLAMP || sup->state == PM_STATE_FAULT_LOCKED) {
            sup->clamp_trip_count++;
            evt = PM_EVT_CLAMP_TRIP;
        } else if (sup->state == PM_STATE_DEGRADED_TMR) {
            sup->tmr_isolation_count++;
            evt = PM_EVT_TMR_ISOLATE;
        }
        pm_blackbox_append(sup, evt, frame->timestamp_us, prev_state, sup->state,
                           faults, force_tmr.voted_value, flow_tmr.voted_value);
    } else if ((sup->tick_count % 500u) == 0u) {
        pm_blackbox_append(sup, PM_EVT_CHECKPOINT, frame->timestamp_us, prev_state, sup->state,
                           faults, force_tmr.voted_value, flow_tmr.voted_value);
    }

    return cmd;
}

bool pm_supervisor_ack_recovery(pm_supervisor_t *sup, uint32_t confirm_magic, uint64_t timestamp_us) {
    if (confirm_magic != PM_ACK_CONFIRM_MAGIC) {
        return false;
    }
    if (sup->state != PM_STATE_EMERGENCY_CLAMP && sup->state != PM_STATE_FAULT_LOCKED) {
        return false;
    }
    if (sup->active_faults != PM_FAULT_NONE || sup->consecutive_clean_ticks < PM_RECOVERY_CLEAN_TICKS) {
        return false;
    }
    pm_state_t prev = sup->state;
    sup->latched_faults = PM_FAULT_NONE;
    sup->state = PM_STATE_ARMED;
    pm_blackbox_append(sup, PM_EVT_RECOVERY_ACK, timestamp_us,
                       prev, sup->state, PM_FAULT_NONE,
                       sup->last_voted_force_mn, sup->last_voted_flow_ulh);
    return true;
}

uint32_t pm_blackbox_count(const pm_supervisor_t *sup) {
    return (sup->bb_write_seq < PM_BLACKBOX_CAPACITY)
               ? sup->bb_write_seq
               : PM_BLACKBOX_CAPACITY;
}

bool pm_blackbox_get(const pm_supervisor_t *sup, uint32_t logical_index, pm_blackbox_entry_t *out_entry) {
    uint32_t count = pm_blackbox_count(sup);
    if (logical_index >= count || out_entry == NULL) {
        return false;
    }
    uint32_t start_seq = sup->bb_write_seq - count;
    uint32_t seq = start_seq + logical_index;
    const pm_blackbox_entry_t *slot = &sup->blackbox[seq & PM_BLACKBOX_MASK];
    if (slot->seq != seq) {
        return false;
    }
    *out_entry = *slot;
    return true;
}

bool pm_blackbox_verify(const pm_supervisor_t *sup, uint32_t *out_verified_count) {
    uint32_t count = pm_blackbox_count(sup);
    if (out_verified_count != NULL) {
        *out_verified_count = 0u;
    }
    if (count == 0u) {
        return false;
    }
    uint32_t start_seq = sup->bb_write_seq - count;
    uint32_t expected_prev = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t seq = start_seq + i;
        const pm_blackbox_entry_t *e = &sup->blackbox[seq & PM_BLACKBOX_MASK];
        if (e->seq != seq) {
            return false;
        }
        if (i == 0u) {
            expected_prev = e->prev_crc32c;
            if (start_seq == 0u && expected_prev != 0x1A2B3C4Du) {
                return false;
            }
        } else if (e->prev_crc32c != expected_prev) {
            return false;
        }
        uint32_t computed = pm_hash_entry_fields(e);
        if (computed != e->chain_crc32c) {
            return false;
        }
        expected_prev = e->chain_crc32c;
    }
    if (expected_prev != sup->bb_tail_crc32c) {
        return false;
    }
    if (out_verified_count != NULL) {
        *out_verified_count = count;
    }
    return true;
}

const char *pm_state_name(pm_state_t state) {
    switch (state) {
        case PM_STATE_INIT:            return "INIT";
        case PM_STATE_ARMED:           return "ARMED";
        case PM_STATE_ACTIVE:          return "ACTIVE";
        case PM_STATE_DEGRADED_TMR:    return "DEGRADED_TMR";
        case PM_STATE_EMERGENCY_CLAMP: return "EMERGENCY_CLAMP";
        case PM_STATE_FAULT_LOCKED:    return "FAULT_LOCKED";
        default:                       return "UNKNOWN";
    }
}
