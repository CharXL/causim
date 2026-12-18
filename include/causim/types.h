#ifndef CAUSIM_TYPES_H
#define CAUSIM_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAUSIM_MAX_AGENTS       16U
#define CAUSIM_MAX_FIBERS       32U
#define CAUSIM_MAX_SHM_REGIONS  16U
#define CAUSIM_MAX_MMIO_REGIONS 16U
#define CAUSIM_MAX_IRQ_VECTORS  256U
#define CAUSIM_MAX_INVARIANTS   32U
#define CAUSIM_MAX_FSMS         16U
#define CAUSIM_CACHELINE_SIZE   64U
#define CAUSIM_DEFAULT_STACK_SZ (64U * 1024U)

typedef uint32_t causim_agent_id_t;
typedef uint32_t causim_fiber_id_t;

#define CAUSIM_AGENT_HOST   ((causim_agent_id_t)0U)
#define CAUSIM_AGENT_DEVICE ((causim_agent_id_t)1U)
#define CAUSIM_AGENT_DMA    ((causim_agent_id_t)2U)
#define CAUSIM_AGENT_IRQ    ((causim_agent_id_t)3U)

typedef enum causim_health {
    CAUSIM_HEALTH_HEALTHY = 0,
    CAUSIM_HEALTH_DEGRADED_CE = 1,
    CAUSIM_HEALTH_FAULT_UE = 2,
    CAUSIM_HEALTH_ISOLATED = 3,
    CAUSIM_HEALTH_RESETTING = 4
} causim_health_t;

typedef enum causim_status {
    CAUSIM_OK = 0,
    CAUSIM_ERR_INVALID_ARG = -1,
    CAUSIM_ERR_NO_MEM = -2,
    CAUSIM_ERR_LIMIT = -3,
    CAUSIM_ERR_DEADLOCK = -4,
    CAUSIM_ERR_LIVELOCK = -5,
    CAUSIM_ERR_INVARIANT = -6,
    CAUSIM_ERR_FSM = -7,
    CAUSIM_ERR_CACHE_CONFLICT = -8,
    CAUSIM_ERR_IO = -9,
    CAUSIM_ERR_BOUNDS = -10
} causim_status_t;

typedef struct causim_config {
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
} causim_config_t;

typedef struct causim_sim     causim_sim_t;
typedef struct causim_vbus    causim_vbus_t;
typedef struct causim_virq    causim_virq_t;
typedef struct causim_checker causim_checker_t;
typedef struct causim_trace   causim_trace_t;

static inline causim_config_t causim_config_default(void) {
    causim_config_t cfg;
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

const char *causim_status_str(causim_status_t st);
const char *causim_health_str(causim_health_t h);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_TYPES_H */
