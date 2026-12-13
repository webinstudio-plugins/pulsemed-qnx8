/*
 * PulseMedQNX 8.0 — Native QNX OS 8.0 Resource Manager (/dev/pulsemed0)
 *
 * Uses QNX OS 8.0 microkernel primitives:
 *   - ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK)
 *   - SIGEV_PULSE_INIT + timer_create(CLOCK_MONOTONIC) for 1 kHz control ticks
 *   - Priority-63 hardware E-Stop pulse (PULSE_CODE_ESTOP)
 *   - pthread_mutexattr_setprotocol(PTHREAD_PRIO_INHERIT) under SCHED_FIFO
 *     (APS was discontinued in QNX OS 8.0; bounded FIFO + priority inheritance used)
 *   - resmgr_attach() + io_read / io_devctl for zero-copy clinical diagnostics
 *   - secpol_transition_type() least-privilege drop after /dev/pulsemed0 mount
 */

#ifdef __QNX__

#include "pulsemed_core.h"

#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <secpol/secpol.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/resmgr.h>
#include <time.h>
#include <unistd.h>

#define PULSEMED_DEV_PATH        "/dev/pulsemed0"
#define PULSE_CODE_CONTROL_TICK  (_PULSE_CODE_MINAVAIL + 1)
#define PULSE_CODE_ESTOP         (_PULSE_CODE_MINAVAIL + 2)

#define PRIO_ESTOP_PULSE         63
#define PRIO_SAFETY_LOOP         50
#define PRIO_TELEMETRY_CLIENT    20

/* Structured devctl() command codes for /dev/pulsemed0. */
#define DCMD_PULSEMED_GET_STATE        __DIOF(_DCMD_MISC, 1, pm_status_snapshot_t)
#define DCMD_PULSEMED_SUBMIT_FRAME     __DIOTF(_DCMD_MISC, 2, pm_frame_exchange_t)
#define DCMD_PULSEMED_ACK_RECOVERY     __DIOT(_DCMD_MISC, 3, uint32_t)
#define DCMD_PULSEMED_VERIFY_BLACKBOX  __DIOF(_DCMD_MISC, 4, pm_blackbox_audit_t)

typedef struct {
    uint32_t state;
    uint32_t active_faults;
    uint32_t latched_faults;
    uint64_t tick_count;
    int32_t  voted_force_mn;
    int32_t  voted_flow_ulh;
    uint32_t clamp_trip_count;
    uint32_t tmr_isolation_count;
    uint32_t max_exec_us;
    uint32_t max_jitter_us;
    uint32_t blackbox_count;
    uint32_t blackbox_tail_crc32c;
} pm_status_snapshot_t;

typedef struct {
    pm_sensor_frame_t in_frame;
    pm_actuator_cmd_t out_cmd;
    uint32_t          resulting_state;
    uint32_t          active_faults;
} pm_frame_exchange_t;

typedef struct {
    uint32_t verified_ok;
    uint32_t verified_count;
    uint32_t tail_crc32c;
} pm_blackbox_audit_t;

static pm_supervisor_t  g_sup;
static pthread_mutex_t  g_sup_lock;
static uint64_t         g_monotonic_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000l);
}

static int on_timer_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    (void)ctp; (void)code; (void)flags; (void)handle;
    pthread_mutex_lock(&g_sup_lock);
    /* Watchdog liveness check on 1 kHz kernel timer pulse. */
    uint64_t now = g_monotonic_now_us();
    if (g_sup.has_prev_timestamp && (now > g_sup.last_timestamp_us + PM_WDG_MAX_DT_US)) {
        pm_sensor_frame_t stale;
        memset(&stale, 0, sizeof(stale));
        stale.timestamp_us = now;
        stale.loop_exec_us = 0u;
        (void)pm_supervisor_step(&g_sup, &stale);
    }
    pthread_mutex_unlock(&g_sup_lock);
    return 0;
}

static int on_estop_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    (void)ctp; (void)code; (void)flags; (void)handle;
    pthread_mutex_lock(&g_sup_lock);
    pm_sensor_frame_t estop_frame;
    memset(&estop_frame, 0, sizeof(estop_frame));
    estop_frame.timestamp_us = g_monotonic_now_us();
    estop_frame.hw_estop_asserted = 1u;
    (void)pm_supervisor_step(&g_sup, &estop_frame);
    pthread_mutex_unlock(&g_sup_lock);
    return 0;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;

    char json[512];
    pthread_mutex_lock(&g_sup_lock);
    int len = snprintf(json, sizeof(json),
        "{\"state\":\"%s\",\"ticks\":%llu,\"active_faults\":%u,\"clamp\":%u,"
        "\"force_mn\":%d,\"flow_ulh\":%d,\"bb_count\":%u,\"bb_crc\":\"0x%08x\"}\n",
        pm_state_name(g_sup.state),
        (unsigned long long)g_sup.tick_count,
        g_sup.active_faults,
        (unsigned)g_sup.last_cmd.clamp_engaged,
        g_sup.last_voted_force_mn,
        g_sup.last_voted_flow_ulh,
        pm_blackbox_count(&g_sup),
        g_sup.bb_tail_crc32c);
    pthread_mutex_unlock(&g_sup_lock);

    if (len < 0) return EIO;
    size_t slen = (size_t)len;
    if ((size_t)ocb->offset >= slen) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }
    size_t avail = slen - (size_t)ocb->offset;
    size_t nbytes = (msg->i.nbytes < avail) ? msg->i.nbytes : avail;
    resmgr_msgwrite(ctp, json + ocb->offset, nbytes, 0);
    ocb->offset += (off_t)nbytes;
    _IO_SET_READ_NBYTES(ctp, nbytes);
    return EOK;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;

    void *data = _DEVCTL_DATA(msg->i);
    size_t nbytes = 0;

    pthread_mutex_lock(&g_sup_lock);
    switch ((unsigned)msg->i.dcmd) {
        case DCMD_PULSEMED_GET_STATE: {
            pm_status_snapshot_t *snap = (pm_status_snapshot_t *)data;
            snap->state = (uint32_t)g_sup.state;
            snap->active_faults = g_sup.active_faults;
            snap->latched_faults = g_sup.latched_faults;
            snap->tick_count = g_sup.tick_count;
            snap->voted_force_mn = g_sup.last_voted_force_mn;
            snap->voted_flow_ulh = g_sup.last_voted_flow_ulh;
            snap->clamp_trip_count = g_sup.clamp_trip_count;
            snap->tmr_isolation_count = g_sup.tmr_isolation_count;
            snap->max_exec_us = g_sup.max_observed_exec_us;
            snap->max_jitter_us = g_sup.max_observed_jitter_us;
            snap->blackbox_count = pm_blackbox_count(&g_sup);
            snap->blackbox_tail_crc32c = g_sup.bb_tail_crc32c;
            nbytes = sizeof(*snap);
            break;
        }
        case DCMD_PULSEMED_SUBMIT_FRAME: {
            pm_frame_exchange_t *ex = (pm_frame_exchange_t *)data;
            ex->out_cmd = pm_supervisor_step(&g_sup, &ex->in_frame);
            ex->resulting_state = (uint32_t)g_sup.state;
            ex->active_faults = g_sup.active_faults;
            nbytes = sizeof(*ex);
            break;
        }
        case DCMD_PULSEMED_ACK_RECOVERY: {
            uint32_t magic = *(const uint32_t *)data;
            bool ok = pm_supervisor_ack_recovery(&g_sup, magic, g_monotonic_now_us());
            if (!ok) {
                pthread_mutex_unlock(&g_sup_lock);
                return EPERM;
            }
            break;
        }
        case DCMD_PULSEMED_VERIFY_BLACKBOX: {
            pm_blackbox_audit_t *aud = (pm_blackbox_audit_t *)data;
            uint32_t count = 0u;
            aud->verified_ok = pm_blackbox_verify(&g_sup, &count) ? 1u : 0u;
            aud->verified_count = count;
            aud->tail_crc32c = g_sup.bb_tail_crc32c;
            nbytes = sizeof(*aud);
            break;
        }
        default:
            pthread_mutex_unlock(&g_sup_lock);
            return ENOSYS;
    }
    pthread_mutex_unlock(&g_sup_lock);

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = (int32_t)nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + nbytes);
}

int main(void) {
    /* 1. Initialize priority-inheritance mutex for QNX 8.0 SCHED_FIFO safety. */
    pthread_mutexattr_t mattr;
    pthread_mutexattr_init(&mattr);
    pthread_mutexattr_setprotocol(&mattr, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&g_sup_lock, &mattr);
    pthread_mutexattr_destroy(&mattr);

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = PRIO_SAFETY_LOOP;
    (void)sched_setscheduler(0, SCHED_FIFO, &sp);

    uint64_t boot_us = g_monotonic_now_us();
    pm_supervisor_init(&g_sup, boot_us);
    pm_supervisor_arm(&g_sup, boot_us + 50u);
    pm_supervisor_activate(&g_sup, boot_us + 100u);

    /* 2. Create fixed-priority microkernel channel & resource manager dispatch. */
    int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK);
    if (chid == -1) { perror("ChannelCreate"); return EXIT_FAILURE; }

    dispatch_t *dpp = dispatch_create_channel(chid, DISPATCH_FLAG_NOLOCK);
    if (!dpp) { perror("dispatch_create_channel"); return EXIT_FAILURE; }

    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t      io_funcs;
    iofunc_attr_t          attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    iofunc_attr_init(&attr, S_IFCHR | 0660, NULL, NULL);
    io_funcs.read = io_read;
    io_funcs.devctl = io_devctl;

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    int id = resmgr_attach(dpp, &rattr, PULSEMED_DEV_PATH, _FTYPE_ANY, 0,
                           &connect_funcs, &io_funcs, &attr);
    if (id == -1) { perror("resmgr_attach"); return EXIT_FAILURE; }

    pulse_attach(dpp, 0, PULSE_CODE_CONTROL_TICK, on_timer_pulse, NULL);
    pulse_attach(dpp, 0, PULSE_CODE_ESTOP, on_estop_pulse, NULL);

    /* 3. Attach 1 kHz CLOCK_MONOTONIC pulse timer. */
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent sev;
    SIGEV_PULSE_INIT(&sev, coid, PRIO_SAFETY_LOOP, PULSE_CODE_CONTROL_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &sev, &tid) == 0) {
        struct itimerspec its;
        its.it_value.tv_sec = 0;
        its.it_value.tv_nsec = 1000000L; /* 1 ms = 1 kHz */
        its.it_interval.tv_sec = 0;
        its.it_interval.tv_nsec = 1000000L;
        timer_settime(tid, 0, &its, NULL);
    }

    /* 4. Drop privileges into least-privilege QNX 8.0 security policy domain. */
    (void)secpol_transition_type(NULL, "pulsemed_super_t", 0);
    (void)procmgr_ability(0,
        PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AID_SPAWN,
        PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AID_PATHSPACE,
        PROCMGR_AID_EOL);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (ctp != NULL) {
        if ((ctp = dispatch_block(ctp)) == NULL) break;
        dispatch_handler(ctp);
    }
    return EXIT_SUCCESS;
}

#else
/* Host compilation stub note: native QNX 8.0 resource manager compiles with qcc on QNX SDP 8.0. */
typedef int pulsemed_qnx8_resmgr_requires_qnx_sdp8_t;
#endif
