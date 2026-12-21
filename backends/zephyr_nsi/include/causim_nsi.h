#ifndef CAUSIM_NSI_H
#define CAUSIM_NSI_H

#include "causim/causim.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize (or re-configure) the global causim instance attached to
 * Zephyr native_sim's discrete-event hardware scheduler (nsi_hw_scheduler).
 *
 * If seed == 0, the seed passed via CLI (--causim-seed=<N>) or
 * CONFIG_CAUSIM_NSI_DEFAULT_SEED is used.
 */
causim_sim_t *causim_nsi_init(uint64_t seed, const causim_config_t *cfg);

/** Return the active causim_sim_t instance (or NULL if not initialized). */
causim_sim_t *causim_nsi_sim(void);

/** Return the deterministic seed selected via CLI (--causim-seed) or Kconfig. */
uint64_t causim_nsi_cli_seed(void);

/** Return the optional trace output path passed via CLI (--causim-trace). */
const char *causim_nsi_cli_trace_path(void);

/** Return the optional JSON report output path passed via CLI (--causim-report). */
const char *causim_nsi_cli_report_path(void);

/** Return the optional comma-separated action script passed via CLI (--causim-script). */
const char *causim_nsi_cli_script(void);

/** Return the optional JSON profile config path passed via CLI (--causim-config). */
const char *causim_nsi_cli_config_path(void);

/**
 * Optionally attach a causim_scenario_t so causim_nsi_finish() includes its
 * action history and fault-gate statistics in --causim-report JSON output.
 */
void causim_nsi_set_scenario(const causim_scenario_t *sc);

/**
 * Run a causim_scenario_t in native_sim: automatically attaches the scenario
 * for JSON reporting, replays --causim-script=<csv> if passed on CLI (for
 * deterministic repro / Delta Debugging shrinking), or otherwise executes
 * num_steps weighted random actions via causim_scenario_run().
 */
causim_status_t causim_nsi_run_scenario(causim_scenario_t *sc, uint64_t num_steps);

/**
 * Map a causim_virq vector [0..CAUSIM_MAX_IRQ_VECTORS-1] onto a real
 * native_sim hardware IRQ line [0..N_IRQS-1] (delivered via hw_irq_ctrl_set_irq).
 */
int causim_nsi_bind_irq(uint32_t causim_vec, unsigned int nsi_irq_line);

/**
 * Synchronize causim's earliest pending virtual timer with nsi_hw_scheduler.
 * Call this after scheduling causim timers or raising causim_virq interrupts
 * from Zephyr application/driver context.
 */
void causim_nsi_sync_event(void);

/**
 * Manually advance causim up to native_sim's current virtual time
 * (nsi_hws_get_time() * 1000 ns) and evaluate all registered invariants.
 */
causim_status_t causim_nsi_sync_now(void);

/**
 * Finalize the simulation, export Perfetto JSON trace (if path or CLI
 * --causim-trace is provided), and return the deterministic run result.
 */
causim_run_result_t causim_nsi_finish(const char *trace_json_path);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_NSI_H */
