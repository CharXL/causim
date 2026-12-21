/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr native_sim (NSI) bridge for causim (libcausim).
 *
 * Runs 100% real upstream Zephyr inside native_sim while delegating
 * hostile bus modeling (causim_vbus), IRQ fault injection (causim_virq),
 * cross-boundary invariant checking (causim_checker), and Perfetto causal
 * tracing (causim_trace) to libcausim in lockstep with nsi_hw_scheduler.
 */

#include "causim_nsi.h"

#include <stdio.h>
#include <string.h>

#include <posix_native_task.h>
#include "irq_ctrl.h"
#include "nsi_cmdline.h"
#include "nsi_hw_scheduler.h"

#ifndef CONFIG_CAUSIM_NSI_DEFAULT_SEED
#define CONFIG_CAUSIM_NSI_DEFAULT_SEED 1
#endif

/* Runner-side bottom-half hooks implemented in causim_nsi_hw_bottom.c */
typedef void (*causim_nsi_hw_cb_t)(uint64_t now_us);
extern void     causim_nsi_hw_set_callback(causim_nsi_hw_cb_t cb);
extern void     causim_nsi_hw_schedule_us(uint64_t target_us);
extern void     causim_nsi_hw_raise_irq(unsigned int nsi_irq_line);
extern uint64_t causim_nsi_hw_now_us(void);

static causim_sim_t            *g_sim = NULL;
static const causim_scenario_t *g_scenario = NULL;
static uint64_t                 g_cli_seed = (uint64_t)CONFIG_CAUSIM_NSI_DEFAULT_SEED;
static const char              *g_cli_trace_path = NULL;
static const char              *g_cli_report_path = NULL;
static const char              *g_cli_script = NULL;
static const char              *g_cli_config_path = NULL;
static bool                     g_irq_bound[CAUSIM_MAX_IRQ_VECTORS];
static unsigned int             g_irq_map[CAUSIM_MAX_IRQ_VECTORS];

static void causim_nsi_irq_sink(causim_sim_t *sim, uint32_t vector, void *ctx) {
    (void)sim;
    (void)ctx;
    if (vector < CAUSIM_MAX_IRQ_VECTORS && g_irq_bound[vector]) {
        causim_nsi_hw_raise_irq(g_irq_map[vector]);
    }
}

static void causim_nsi_rearm_timer(void) {
    if (!g_sim || causim_sim_is_failed(g_sim)) {
        causim_nsi_hw_schedule_us(NSI_NEVER);
        return;
    }

    uint64_t next_ns = causim_sim_next_event_ns(g_sim);
    if (next_ns == UINT64_MAX) {
        causim_nsi_hw_schedule_us(NSI_NEVER);
        return;
    }

    uint64_t now_us = causim_nsi_hw_now_us();
    uint64_t next_us = (next_ns + 999ULL) / 1000ULL;
    if (next_us < now_us) {
        next_us = now_us;
    }
    causim_nsi_hw_schedule_us(next_us);
}

static void causim_nsi_event_cb(uint64_t now_us) {
    if (!g_sim) {
        return;
    }
    uint64_t now_ns = now_us * 1000ULL;
    (void)causim_sim_step_to_ns(g_sim, now_ns);
    causim_nsi_rearm_timer();
}

static void causim_nsi_register_cmdline(void) {
    static struct args_struct_t causim_args[] = {
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "causim-seed",
            .name = "seed",
            .type = 'U',
            .dest = (void *)&g_cli_seed,
            .descript = "64-bit deterministic seed for libcausim fault injection",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "causim-trace",
            .name = "path",
            .type = 's',
            .dest = (void *)&g_cli_trace_path,
            .descript = "Output path for Perfetto JSON causal trace",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "causim-report",
            .name = "path",
            .type = 's',
            .dest = (void *)&g_cli_report_path,
            .descript = "Output path for structured JSON run/failure report",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "causim-script",
            .name = "csv",
            .type = 's',
            .dest = (void *)&g_cli_script,
            .descript = "Comma-separated action IDs to replay deterministically (e.g. 0,0,2,1)",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "causim-config",
            .name = "path",
            .type = 's',
            .dest = (void *)&g_cli_config_path,
            .descript = "JSON profile overriding scenario steps, action weights, and fault gates",
        },
        ARG_TABLE_ENDMARKER,
    };
    nsi_add_command_line_opts(causim_args);
}

NATIVE_TASK(causim_nsi_register_cmdline, PRE_BOOT_1, 100);

static void causim_nsi_on_exit(void) {
    if (!g_sim) {
        return;
    }
    (void)causim_nsi_finish(NULL);
    causim_sim_destroy(g_sim);
    g_sim = NULL;
    causim_nsi_hw_set_callback(NULL);
}

NATIVE_TASK(causim_nsi_on_exit, ON_EXIT, 100);

uint64_t causim_nsi_cli_seed(void) {
    return g_cli_seed;
}

const char *causim_nsi_cli_trace_path(void) {
    return g_cli_trace_path;
}

const char *causim_nsi_cli_report_path(void) {
    return g_cli_report_path;
}

const char *causim_nsi_cli_script(void) {
    return g_cli_script;
}

const char *causim_nsi_cli_config_path(void) {
    return g_cli_config_path;
}

void causim_nsi_set_scenario(const causim_scenario_t *sc) {
    g_scenario = sc;
}

causim_status_t causim_nsi_run_scenario(causim_scenario_t *sc, uint64_t num_steps) {
    if (!sc) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    causim_nsi_set_scenario(sc);
    if (g_cli_config_path && g_cli_config_path[0]) {
        causim_status_t cfg_st = causim_scenario_apply_config_file(sc, g_cli_config_path);
        if (cfg_st != CAUSIM_OK) {
            if (sc->sim) {
                causim_sim_fail(sc->sim, cfg_st,
                                "failed to apply --causim-config='%s'", g_cli_config_path);
            }
            return cfg_st;
        }
    }
    if (g_cli_report_path && g_cli_report_path[0]) {
        causim_scenario_set_checkpoint_report(sc, g_cli_report_path);
    }
    if (g_cli_script && g_cli_script[0]) {
        static uint32_t script_buf[CAUSIM_SCENARIO_MAX_HISTORY];
        size_t count = 0U;
        causim_status_t st = causim_script_parse_csv(
            g_cli_script, script_buf, CAUSIM_SCENARIO_MAX_HISTORY, &count);
        if (st != CAUSIM_OK) {
            if (sc->sim) {
                causim_sim_fail(sc->sim, st, "invalid --causim-script='%s'", g_cli_script);
            }
            return st;
        }
        return causim_scenario_run_script(sc, script_buf, count);
    }
    return causim_scenario_run(sc, num_steps);
}

causim_sim_t *causim_nsi_init(uint64_t seed, const causim_config_t *cfg) {
    if (g_sim) {
        causim_sim_destroy(g_sim);
        g_sim = NULL;
    }
    g_scenario = NULL;
    memset(g_irq_bound, 0, sizeof(g_irq_bound));
    memset(g_irq_map, 0, sizeof(g_irq_map));

    causim_config_t effective = cfg ? *cfg : causim_config_default();
    if (!cfg) {
        effective.max_steps = 0U;
        effective.livelock_step_limit = 0U;
    }

    uint64_t use_seed = (seed != 0ULL) ? seed : g_cli_seed;
    g_sim = causim_sim_create(use_seed, &effective);
    if (!g_sim) {
        return NULL;
    }

    causim_nsi_hw_set_callback(causim_nsi_event_cb);
    causim_virq_set_external_sink(causim_sim_virq(g_sim), causim_nsi_irq_sink, NULL);
    causim_nsi_rearm_timer();
    return g_sim;
}

causim_sim_t *causim_nsi_sim(void) {
    return g_sim;
}

int causim_nsi_bind_irq(uint32_t causim_vec, unsigned int nsi_irq_line) {
    if (causim_vec >= CAUSIM_MAX_IRQ_VECTORS || nsi_irq_line >= N_IRQS) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    g_irq_bound[causim_vec] = true;
    g_irq_map[causim_vec] = nsi_irq_line;
    return CAUSIM_OK;
}

void causim_nsi_sync_event(void) {
    causim_nsi_rearm_timer();
}

causim_status_t causim_nsi_sync_now(void) {
    if (!g_sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    uint64_t now_ns = causim_nsi_hw_now_us() * 1000ULL;
    causim_status_t st = causim_sim_step_to_ns(g_sim, now_ns);
    causim_nsi_rearm_timer();
    return st;
}

causim_run_result_t causim_nsi_finish(const char *trace_json_path) {
    if (!g_sim) {
        causim_run_result_t empty;
        memset(&empty, 0, sizeof(empty));
        empty.status = CAUSIM_ERR_INVALID_ARG;
        snprintf(empty.reason, sizeof(empty.reason), "causim_nsi not initialized");
        return empty;
    }

    (void)causim_nsi_sync_now();
    causim_run_result_t res = causim_sim_result(g_sim);

    const char *path = (trace_json_path && trace_json_path[0]) ? trace_json_path : g_cli_trace_path;
    if (path && path[0]) {
        (void)causim_trace_export_perfetto(causim_sim_trace(g_sim), path);
    }

    if (g_cli_report_path && g_cli_report_path[0]) {
        (void)causim_report_export_json(g_sim, g_scenario, g_cli_report_path);
    }

    return res;
}
