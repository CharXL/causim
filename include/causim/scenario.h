#ifndef CAUSIM_SCENARIO_H
#define CAUSIM_SCENARIO_H

#include "causim/types.h"
#include "causim/kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAUSIM_SCENARIO_MAX_ACTIONS  32U
#define CAUSIM_SCENARIO_MAX_GATES    16U
#define CAUSIM_SCENARIO_MAX_HISTORY  4096U

/* ============================================================================
 * Deterministic Fault Gate
 *
 * Reusable fault-injection switch for driver/bus/subsystem hooks (e.g. -EAGAIN,
 * IRQ drop, CRC error, consumer stall). Supports probabilistic, periodic,
 * one-shot, and script-driven modes (foundation for automated shrinking).
 * ============================================================================ */

typedef enum causim_fault_mode {
    CAUSIM_FAULT_OFF = 0,
    CAUSIM_FAULT_PROB_PPM,    /* Fire with prob_ppm (0..1000000) via sim PRNG */
    CAUSIM_FAULT_ONESHOT_AT,  /* Fire on calls [target_call .. target_call + burst - 1] */
    CAUSIM_FAULT_EVERY_N,     /* Fire every period_n calls (1-indexed: N, 2N, ...) */
    CAUSIM_FAULT_MASK64       /* Fire on call i (0..63) iff (mask64 >> i) & 1 */
} causim_fault_mode_t;

typedef struct causim_fault_gate {
    char                name[48];
    causim_fault_mode_t mode;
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
} causim_fault_gate_t;

void causim_fault_gate_init_off(causim_fault_gate_t *g, const char *name);
void causim_fault_gate_init_prob(causim_fault_gate_t *g, const char *name,
                                 uint32_t prob_ppm, uint64_t max_hits,
                                 uint64_t cooldown_calls);
void causim_fault_gate_init_oneshot(causim_fault_gate_t *g, const char *name,
                                    uint64_t target_call, uint64_t burst_len);
void causim_fault_gate_init_periodic(causim_fault_gate_t *g, const char *name,
                                     uint64_t period_n, uint64_t max_hits);
void causim_fault_gate_init_mask64(causim_fault_gate_t *g, const char *name,
                                   uint64_t mask64);

/* Reset call/hit counters without changing mode configuration. */
void causim_fault_gate_reset(causim_fault_gate_t *g);

/* Evaluate whether the fault triggers on this hook invocation.
 * Records a Perfetto trace event and counter whenever a fault fires. */
bool causim_fault_gate_should_fire(causim_fault_gate_t *g, causim_sim_t *sim);

/* ============================================================================
 * Deterministic Weighted Scenario Engine
 *
 * Drives randomized or scripted action sequences across Fiber, native_sim, and
 * QEMU Co-Sim backends, recording the exact action recipe for replay & reports.
 * ============================================================================ */

typedef bool (*causim_action_pred_fn)(causim_sim_t *sim, void *ctx);
typedef void (*causim_action_run_fn)(causim_sim_t *sim, uint64_t step_idx, void *ctx);
typedef void (*causim_scenario_step_fn)(causim_sim_t *sim, uint64_t step_idx, void *ctx);

typedef struct causim_scenario_action_cfg {
    const char           *name;
    uint32_t              weight;         /* Relative PRNG weight (0 = script-only) */
    uint32_t              cooldown_steps; /* Min steps before action can repeat */
    bool                  is_fault;       /* Marks fault-injection actions in reports */
    causim_action_pred_fn can_run;        /* Optional precondition (NULL = always ready) */
    causim_action_run_fn  run;            /* Required execution callback */
    void                 *ctx;
} causim_scenario_action_cfg_t;

typedef struct causim_scenario_action {
    char                  name[48];
    uint32_t              weight;
    uint32_t              cooldown_steps;
    bool                  is_fault;
    causim_action_pred_fn can_run;
    causim_action_run_fn  run;
    void                 *ctx;
    uint64_t              exec_count;
    uint64_t              last_step;
    bool                  has_run;
} causim_scenario_action_t;

typedef struct causim_scenario_record {
    uint64_t step_idx;
    uint64_t ts_ns;
    uint32_t action_id;
} causim_scenario_record_t;

typedef struct causim_scenario {
    causim_sim_t             *sim;
    char                      name[64];
    causim_scenario_action_t  actions[CAUSIM_SCENARIO_MAX_ACTIONS];
    size_t                    action_count;
    causim_fault_gate_t      *gates[CAUSIM_SCENARIO_MAX_GATES];
    size_t                    gate_count;
    causim_scenario_step_fn   on_step;
    void                     *on_step_ctx;
    causim_scenario_record_t  history[CAUSIM_SCENARIO_MAX_HISTORY];
    size_t                    history_count;
    uint64_t                  total_steps_executed;
    bool                      history_truncated;
    const char               *checkpoint_report_path;
    uint64_t                  config_steps_override;
} causim_scenario_t;

void causim_scenario_init(causim_scenario_t *sc, causim_sim_t *sim, const char *name);

/* Optional crash-safe checkpoint path: when set (e.g. during --report-on-fail),
 * causim exports the incremental JSON report right before each action runs so
 * ASan/UBSan/SIGABRT crashes still leave an intact action_script for shrinking. */
void causim_scenario_set_checkpoint_report(causim_scenario_t *sc, const char *json_path);

/* Declarative JSON Scenario & Fault Profile (v0.6)
 *
 * Loads runtime overrides without editing or recompiling C code:
 *   - "steps": <uint64> (overrides num_steps in causim_scenario_run)
 *   - "actions": { "<name>": <weight> | { "weight", "cooldown_steps", "is_fault" } }
 *   - "fault_gates": { "<name>": { "mode", "prob_ppm", "target_call", "burst_len",
 *                                  "period_n", "mask64", "max_hits", "cooldown_calls" } }
 * Unknown top-level keys or action/gate names are ignored so profiles can be shared. */
causim_status_t causim_scenario_apply_config_json(causim_scenario_t *sc,
                                                  const char *json_str);
causim_status_t causim_scenario_apply_config_file(causim_scenario_t *sc,
                                                  const char *json_path);
uint64_t        causim_scenario_effective_steps(const causim_scenario_t *sc,
                                                uint64_t default_steps);

/* Register an action; returns non-negative action_id or negative causim_status_t. */
int  causim_scenario_add_action(causim_scenario_t *sc,
                                const causim_scenario_action_cfg_t *cfg);

/* Attach a fault gate so its stats are automatically included in JSON reports. */
int  causim_scenario_attach_gate(causim_scenario_t *sc, causim_fault_gate_t *gate);

/* Optional hook invoked after each action step (e.g. advance external simulator clock). */
void causim_scenario_set_step_hook(causim_scenario_t *sc,
                                   causim_scenario_step_fn on_step, void *ctx);

/* Execute one weighted random step. Returns executed action_id (>= 0),
 * CAUSIM_ERR_LIMIT if no action was eligible, or failure status if sim failed. */
int  causim_scenario_step_once(causim_scenario_t *sc);

/* Execute up to num_steps weighted random actions, stopping early on sim failure. */
causim_status_t causim_scenario_run(causim_scenario_t *sc, uint64_t num_steps);

/* Deterministically replay an explicit sequence of action IDs (for repro / shrinking). */
causim_status_t causim_scenario_run_script(causim_scenario_t *sc,
                                           const uint32_t *action_ids,
                                           size_t count);

/* Parse a comma-separated action-ID script (e.g. "0,0,2,1") into out_ids[0..max_ids).
 * Returns CAUSIM_OK on success and writes parsed count to *out_count. */
causim_status_t causim_script_parse_csv(const char *csv,
                                        uint32_t *out_ids, size_t max_ids,
                                        size_t *out_count);

/* ============================================================================
 * Automated Delta-Debugging Shrinkers (v0.4b)
 *
 * Minimizes a failing action script or 64-bit fault bitmask to a 1-minimal
 * reproducing sequence.
 * ============================================================================ */

typedef bool (*causim_script_fails_fn)(const uint32_t *script, size_t len, void *ctx);
typedef bool (*causim_mask64_fails_fn)(uint64_t mask, void *ctx);

typedef struct causim_shrink_stats {
    size_t initial_len;   /* Initial script length or popcount */
    size_t final_len;     /* Minimized script length or popcount */
    size_t trials;        /* Total predicate evaluations executed */
} causim_shrink_stats_t;

/* Shrink an action script using Zeller's ddmin algorithm + 1-minimal sweep.
 * Copies minimized script into out_script (capacity >= initial_len) and sets *out_len.
 * max_trials == 0 means unlimited. Returns CAUSIM_OK if initial script reproduces,
 * CAUSIM_ERR_INVALID_ARG if initial script does not fail or args are invalid. */
causim_status_t causim_shrink_action_script(const uint32_t *initial_script,
                                            size_t initial_len,
                                            causim_script_fails_fn fails_fn,
                                            void *ctx,
                                            size_t max_trials,
                                            uint32_t *out_script,
                                            size_t *out_len,
                                            causim_shrink_stats_t *out_stats);

/* Shrink a 64-bit fault bitmask (e.g. causim_fault_gate_t.fired_mask64) to a
 * 1-minimal subset of set bits that still triggers fails_fn(mask, ctx). */
causim_status_t causim_shrink_mask64(uint64_t initial_mask,
                                     causim_mask64_fails_fn fails_fn,
                                     void *ctx,
                                     size_t max_trials,
                                     uint64_t *out_mask,
                                     causim_shrink_stats_t *out_stats);

/* ============================================================================
 * Structured JSON Run / Failure Report
 * ============================================================================ */

/* Export a machine-readable JSON report for CI, seed_runner, AI agents, and shrinkers.
 * sc may be NULL to export simulation-only summary without scenario action history. */
int causim_report_export_json(const causim_sim_t *sim,
                              const causim_scenario_t *sc,
                              const char *json_path);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_SCENARIO_H */
