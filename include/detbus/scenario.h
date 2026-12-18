#ifndef DETBUS_SCENARIO_H
#define DETBUS_SCENARIO_H

#include "detbus/types.h"
#include "detbus/kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DETBUS_SCENARIO_MAX_ACTIONS  32U
#define DETBUS_SCENARIO_MAX_GATES    16U
#define DETBUS_SCENARIO_MAX_HISTORY  4096U

/* ============================================================================
 * Deterministic Fault Gate
 *
 * Reusable fault-injection switch for driver/bus/subsystem hooks (e.g. -EAGAIN,
 * IRQ drop, CRC error, consumer stall). Supports probabilistic, periodic,
 * one-shot, and script-driven modes (foundation for automated shrinking).
 * ============================================================================ */

typedef enum detbus_fault_mode {
    DETBUS_FAULT_OFF = 0,
    DETBUS_FAULT_PROB_PPM,    /* Fire with prob_ppm (0..1000000) via sim PRNG */
    DETBUS_FAULT_ONESHOT_AT,  /* Fire on calls [target_call .. target_call + burst - 1] */
    DETBUS_FAULT_EVERY_N,     /* Fire every period_n calls (1-indexed: N, 2N, ...) */
    DETBUS_FAULT_MASK64       /* Fire on call i (0..63) iff (mask64 >> i) & 1 */
} detbus_fault_mode_t;

typedef struct detbus_fault_gate {
    char                name[48];
    detbus_fault_mode_t mode;
    uint32_t            prob_ppm;
    uint64_t            target_call;
    uint64_t            burst_len;
    uint64_t            period_n;
    uint64_t            mask64;
    uint64_t            max_hits;       /* 0 = unlimited */
    uint64_t            cooldown_calls; /* Minimum calls between two hits */
    uint64_t            calls;
    uint64_t            hits;
    uint64_t            last_hit_call;
    uint64_t            fired_mask64;   /* Bitmask of call indices [0..63] that fired */
    bool                has_hit;
} detbus_fault_gate_t;

void detbus_fault_gate_init_off(detbus_fault_gate_t *g, const char *name);
void detbus_fault_gate_init_prob(detbus_fault_gate_t *g, const char *name,
                                 uint32_t prob_ppm, uint64_t max_hits,
                                 uint64_t cooldown_calls);
void detbus_fault_gate_init_oneshot(detbus_fault_gate_t *g, const char *name,
                                    uint64_t target_call, uint64_t burst_len);
void detbus_fault_gate_init_periodic(detbus_fault_gate_t *g, const char *name,
                                     uint64_t period_n, uint64_t max_hits);
void detbus_fault_gate_init_mask64(detbus_fault_gate_t *g, const char *name,
                                   uint64_t mask64);

/* Reset call/hit counters without changing mode configuration. */
void detbus_fault_gate_reset(detbus_fault_gate_t *g);

/* Evaluate whether the fault triggers on this hook invocation.
 * Records a Perfetto trace event and counter whenever a fault fires. */
bool detbus_fault_gate_should_fire(detbus_fault_gate_t *g, detbus_sim_t *sim);

/* ============================================================================
 * Deterministic Weighted Scenario Engine
 *
 * Drives randomized or scripted action sequences across Fiber, native_sim, and
 * QEMU Co-Sim backends, recording the exact action recipe for replay & reports.
 * ============================================================================ */

typedef bool (*detbus_action_pred_fn)(detbus_sim_t *sim, void *ctx);
typedef void (*detbus_action_run_fn)(detbus_sim_t *sim, uint64_t step_idx, void *ctx);
typedef void (*detbus_scenario_step_fn)(detbus_sim_t *sim, uint64_t step_idx, void *ctx);

typedef struct detbus_scenario_action_cfg {
    const char           *name;
    uint32_t              weight;         /* Relative PRNG weight (0 = script-only) */
    uint32_t              cooldown_steps; /* Min steps before action can repeat */
    bool                  is_fault;       /* Marks fault-injection actions in reports */
    detbus_action_pred_fn can_run;        /* Optional precondition (NULL = always ready) */
    detbus_action_run_fn  run;            /* Required execution callback */
    void                 *ctx;
} detbus_scenario_action_cfg_t;

typedef struct detbus_scenario_action {
    char                  name[48];
    uint32_t              weight;
    uint32_t              cooldown_steps;
    bool                  is_fault;
    detbus_action_pred_fn can_run;
    detbus_action_run_fn  run;
    void                 *ctx;
    uint64_t              exec_count;
    uint64_t              last_step;
    bool                  has_run;
} detbus_scenario_action_t;

typedef struct detbus_scenario_record {
    uint64_t step_idx;
    uint64_t ts_ns;
    uint32_t action_id;
} detbus_scenario_record_t;

typedef struct detbus_scenario {
    detbus_sim_t             *sim;
    char                      name[64];
    detbus_scenario_action_t  actions[DETBUS_SCENARIO_MAX_ACTIONS];
    size_t                    action_count;
    detbus_fault_gate_t      *gates[DETBUS_SCENARIO_MAX_GATES];
    size_t                    gate_count;
    detbus_scenario_step_fn   on_step;
    void                     *on_step_ctx;
    detbus_scenario_record_t  history[DETBUS_SCENARIO_MAX_HISTORY];
    size_t                    history_count;
    uint64_t                  total_steps_executed;
    bool                      history_truncated;
} detbus_scenario_t;

void detbus_scenario_init(detbus_scenario_t *sc, detbus_sim_t *sim, const char *name);

/* Register an action; returns non-negative action_id or negative detbus_status_t. */
int  detbus_scenario_add_action(detbus_scenario_t *sc,
                                const detbus_scenario_action_cfg_t *cfg);

/* Attach a fault gate so its stats are automatically included in JSON reports. */
int  detbus_scenario_attach_gate(detbus_scenario_t *sc, detbus_fault_gate_t *gate);

/* Optional hook invoked after each action step (e.g. advance external simulator clock). */
void detbus_scenario_set_step_hook(detbus_scenario_t *sc,
                                   detbus_scenario_step_fn on_step, void *ctx);

/* Execute one weighted random step. Returns executed action_id (>= 0),
 * DETBUS_ERR_LIMIT if no action was eligible, or failure status if sim failed. */
int  detbus_scenario_step_once(detbus_scenario_t *sc);

/* Execute up to num_steps weighted random actions, stopping early on sim failure. */
detbus_status_t detbus_scenario_run(detbus_scenario_t *sc, uint64_t num_steps);

/* Deterministically replay an explicit sequence of action IDs (for repro / shrinking). */
detbus_status_t detbus_scenario_run_script(detbus_scenario_t *sc,
                                           const uint32_t *action_ids,
                                           size_t count);

/* Parse a comma-separated action-ID script (e.g. "0,0,2,1") into out_ids[0..max_ids).
 * Returns DETBUS_OK on success and writes parsed count to *out_count. */
detbus_status_t detbus_script_parse_csv(const char *csv,
                                        uint32_t *out_ids, size_t max_ids,
                                        size_t *out_count);

/* ============================================================================
 * Automated Delta-Debugging Shrinkers (v0.4b)
 *
 * Minimizes a failing action script or 64-bit fault bitmask to a 1-minimal
 * reproducing sequence.
 * ============================================================================ */

typedef bool (*detbus_script_fails_fn)(const uint32_t *script, size_t len, void *ctx);
typedef bool (*detbus_mask64_fails_fn)(uint64_t mask, void *ctx);

typedef struct detbus_shrink_stats {
    size_t initial_len;   /* Initial script length or popcount */
    size_t final_len;     /* Minimized script length or popcount */
    size_t trials;        /* Total predicate evaluations executed */
} detbus_shrink_stats_t;

/* Shrink an action script using Zeller's ddmin algorithm + 1-minimal sweep.
 * Copies minimized script into out_script (capacity >= initial_len) and sets *out_len.
 * max_trials == 0 means unlimited. Returns DETBUS_OK if initial script reproduces,
 * DETBUS_ERR_INVALID_ARG if initial script does not fail or args are invalid. */
detbus_status_t detbus_shrink_action_script(const uint32_t *initial_script,
                                            size_t initial_len,
                                            detbus_script_fails_fn fails_fn,
                                            void *ctx,
                                            size_t max_trials,
                                            uint32_t *out_script,
                                            size_t *out_len,
                                            detbus_shrink_stats_t *out_stats);

/* Shrink a 64-bit fault bitmask (e.g. detbus_fault_gate_t.fired_mask64) to a
 * 1-minimal subset of set bits that still triggers fails_fn(mask, ctx). */
detbus_status_t detbus_shrink_mask64(uint64_t initial_mask,
                                     detbus_mask64_fails_fn fails_fn,
                                     void *ctx,
                                     size_t max_trials,
                                     uint64_t *out_mask,
                                     detbus_shrink_stats_t *out_stats);

/* ============================================================================
 * Structured JSON Run / Failure Report
 * ============================================================================ */

/* Export a machine-readable JSON report for CI, seed_runner, AI agents, and shrinkers.
 * sc may be NULL to export simulation-only summary without scenario action history. */
int detbus_report_export_json(const detbus_sim_t *sim,
                              const detbus_scenario_t *sc,
                              const char *json_path);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_SCENARIO_H */
