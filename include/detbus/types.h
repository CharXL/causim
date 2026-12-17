#ifndef DETBUS_TYPES_H
#define DETBUS_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DETBUS_MAX_AGENTS       16U
#define DETBUS_MAX_FIBERS       32U
#define DETBUS_MAX_SHM_REGIONS  16U
#define DETBUS_MAX_MMIO_REGIONS 16U
#define DETBUS_MAX_IRQ_VECTORS  256U
#define DETBUS_MAX_INVARIANTS   32U
#define DETBUS_MAX_FSMS         16U
#define DETBUS_CACHELINE_SIZE   64U
#define DETBUS_DEFAULT_STACK_SZ (64U * 1024U)

typedef uint32_t detbus_agent_id_t;
typedef uint32_t detbus_fiber_id_t;

#define DETBUS_AGENT_HOST   ((detbus_agent_id_t)0U)
#define DETBUS_AGENT_DEVICE ((detbus_agent_id_t)1U)
#define DETBUS_AGENT_DMA    ((detbus_agent_id_t)2U)
#define DETBUS_AGENT_IRQ    ((detbus_agent_id_t)3U)

typedef enum detbus_health {
    DETBUS_HEALTH_HEALTHY = 0,
    DETBUS_HEALTH_DEGRADED_CE = 1,
    DETBUS_HEALTH_FAULT_UE = 2,
    DETBUS_HEALTH_ISOLATED = 3,
    DETBUS_HEALTH_RESETTING = 4
} detbus_health_t;

typedef enum detbus_status {
    DETBUS_OK = 0,
    DETBUS_ERR_INVALID_ARG = -1,
    DETBUS_ERR_NO_MEM = -2,
    DETBUS_ERR_LIMIT = -3,
    DETBUS_ERR_DEADLOCK = -4,
    DETBUS_ERR_LIVELOCK = -5,
    DETBUS_ERR_INVARIANT = -6,
    DETBUS_ERR_FSM = -7,
    DETBUS_ERR_CACHE_CONFLICT = -8,
    DETBUS_ERR_IO = -9,
    DETBUS_ERR_BOUNDS = -10
} detbus_status_t;

typedef struct detbus_config {
    uint64_t max_steps;
    uint64_t livelock_step_limit;     /* Fail if no progress for N steps (0 = disabled) */
    uint32_t chaos_yield_prob_ppm;    /* Yield probability at implicit bus hooks (0..1000000) */
    uint32_t store_drain_prob_ppm;    /* Probability to randomly drain a pending store entry */
    uint32_t store_reorder_prob_ppm;  /* Probability to pick an out-of-order store entry */
    bool     enable_store_buffer;     /* Model weakly-ordered store buffer (catches missing wmb) */
    bool     enable_cache_model;      /* Model non-coherent 64B cache (catches missing flush/inv) */
    bool     detect_false_sharing;    /* Fail when two agents dirty the same cache line */
    bool     enable_trace;            /* Record deterministic trace events */
    uint32_t max_trace_events;        /* Capacity of trace buffer (0 = default 65536) */
} detbus_config_t;

typedef struct detbus_sim     detbus_sim_t;
typedef struct detbus_vbus    detbus_vbus_t;
typedef struct detbus_virq    detbus_virq_t;
typedef struct detbus_checker detbus_checker_t;
typedef struct detbus_trace   detbus_trace_t;

static inline detbus_config_t detbus_config_default(void) {
    detbus_config_t cfg;
    cfg.max_steps = 50000U;
    cfg.livelock_step_limit = 5000U;
    cfg.chaos_yield_prob_ppm = 350000U;
    cfg.store_drain_prob_ppm = 400000U;
    cfg.store_reorder_prob_ppm = 500000U;
    cfg.enable_store_buffer = true;
    cfg.enable_cache_model = true;
    cfg.detect_false_sharing = true;
    cfg.enable_trace = true;
    cfg.max_trace_events = 65536U;
    return cfg;
}

const char *detbus_status_str(detbus_status_t st);
const char *detbus_health_str(detbus_health_t h);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_TYPES_H */
