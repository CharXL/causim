#ifndef DETBUS_NSI_H
#define DETBUS_NSI_H

#include "detbus/detbus.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize (or re-configure) the global detbus instance attached to
 * Zephyr native_sim's discrete-event hardware scheduler (nsi_hw_scheduler).
 *
 * If seed == 0, the seed passed via CLI (--detbus-seed=<N>) or
 * CONFIG_DETBUS_NSI_DEFAULT_SEED is used.
 */
detbus_sim_t *detbus_nsi_init(uint64_t seed, const detbus_config_t *cfg);

/** Return the active detbus_sim_t instance (or NULL if not initialized). */
detbus_sim_t *detbus_nsi_sim(void);

/** Return the deterministic seed selected via CLI (--detbus-seed) or Kconfig. */
uint64_t detbus_nsi_cli_seed(void);

/** Return the optional trace output path passed via CLI (--detbus-trace). */
const char *detbus_nsi_cli_trace_path(void);

/** Return the optional JSON report output path passed via CLI (--detbus-report). */
const char *detbus_nsi_cli_report_path(void);

/** Return the optional comma-separated action script passed via CLI (--detbus-script). */
const char *detbus_nsi_cli_script(void);

/**
 * Optionally attach a detbus_scenario_t so detbus_nsi_finish() includes its
 * action history and fault-gate statistics in --detbus-report JSON output.
 */
void detbus_nsi_set_scenario(const detbus_scenario_t *sc);

/**
 * Run a detbus_scenario_t in native_sim: automatically attaches the scenario
 * for JSON reporting, replays --detbus-script=<csv> if passed on CLI (for
 * deterministic repro / Delta Debugging shrinking), or otherwise executes
 * num_steps weighted random actions via detbus_scenario_run().
 */
detbus_status_t detbus_nsi_run_scenario(detbus_scenario_t *sc, uint64_t num_steps);

/**
 * Map a detbus_virq vector [0..DETBUS_MAX_IRQ_VECTORS-1] onto a real
 * native_sim hardware IRQ line [0..N_IRQS-1] (delivered via hw_irq_ctrl_set_irq).
 */
int detbus_nsi_bind_irq(uint32_t detbus_vec, unsigned int nsi_irq_line);

/**
 * Synchronize detbus's earliest pending virtual timer with nsi_hw_scheduler.
 * Call this after scheduling detbus timers or raising detbus_virq interrupts
 * from Zephyr application/driver context.
 */
void detbus_nsi_sync_event(void);

/**
 * Manually advance detbus up to native_sim's current virtual time
 * (nsi_hws_get_time() * 1000 ns) and evaluate all registered invariants.
 */
detbus_status_t detbus_nsi_sync_now(void);

/**
 * Finalize the simulation, export Perfetto JSON trace (if path or CLI
 * --detbus-trace is provided), and return the deterministic run result.
 */
detbus_run_result_t detbus_nsi_finish(const char *trace_json_path);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_NSI_H */
