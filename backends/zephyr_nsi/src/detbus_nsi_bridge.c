/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr native_sim (NSI) bridge for deterministic-bus (libdetbus).
 *
 * Runs 100% real upstream Zephyr inside native_sim while delegating
 * hostile bus modeling (detbus_vbus), IRQ fault injection (detbus_virq),
 * cross-boundary invariant checking (detbus_checker), and Perfetto causal
 * tracing (detbus_trace) to libdetbus in lockstep with nsi_hw_scheduler.
 */

#include "detbus_nsi.h"

#include <stdio.h>
#include <string.h>

#include <posix_native_task.h>
#include "irq_ctrl.h"
#include "nsi_cmdline.h"
#include "nsi_hw_scheduler.h"

#ifndef CONFIG_DETBUS_NSI_DEFAULT_SEED
#define CONFIG_DETBUS_NSI_DEFAULT_SEED 1
#endif

/* Runner-side bottom-half hooks implemented in detbus_nsi_hw_bottom.c */
typedef void (*detbus_nsi_hw_cb_t)(uint64_t now_us);
extern void     detbus_nsi_hw_set_callback(detbus_nsi_hw_cb_t cb);
extern void     detbus_nsi_hw_schedule_us(uint64_t target_us);
extern void     detbus_nsi_hw_raise_irq(unsigned int nsi_irq_line);
extern uint64_t detbus_nsi_hw_now_us(void);

static detbus_sim_t            *g_sim = NULL;
static const detbus_scenario_t *g_scenario = NULL;
static uint64_t                 g_cli_seed = (uint64_t)CONFIG_DETBUS_NSI_DEFAULT_SEED;
static const char              *g_cli_trace_path = NULL;
static const char              *g_cli_report_path = NULL;
static const char              *g_cli_script = NULL;
static bool                     g_irq_bound[DETBUS_MAX_IRQ_VECTORS];
static unsigned int             g_irq_map[DETBUS_MAX_IRQ_VECTORS];

static void detbus_nsi_irq_sink(detbus_sim_t *sim, uint32_t vector, void *ctx) {
    (void)sim;
    (void)ctx;
    if (vector < DETBUS_MAX_IRQ_VECTORS && g_irq_bound[vector]) {
        detbus_nsi_hw_raise_irq(g_irq_map[vector]);
    }
}

static void detbus_nsi_rearm_timer(void) {
    if (!g_sim || detbus_sim_is_failed(g_sim)) {
        detbus_nsi_hw_schedule_us(NSI_NEVER);
        return;
    }

    uint64_t next_ns = detbus_sim_next_event_ns(g_sim);
    if (next_ns == UINT64_MAX) {
        detbus_nsi_hw_schedule_us(NSI_NEVER);
        return;
    }

    uint64_t now_us = detbus_nsi_hw_now_us();
    uint64_t next_us = (next_ns + 999ULL) / 1000ULL;
    if (next_us < now_us) {
        next_us = now_us;
    }
    detbus_nsi_hw_schedule_us(next_us);
}

static void detbus_nsi_event_cb(uint64_t now_us) {
    if (!g_sim) {
        return;
    }
    uint64_t now_ns = now_us * 1000ULL;
    (void)detbus_sim_step_to_ns(g_sim, now_ns);
    detbus_nsi_rearm_timer();
}

static void detbus_nsi_register_cmdline(void) {
    static struct args_struct_t detbus_args[] = {
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "detbus-seed",
            .name = "seed",
            .type = 'U',
            .dest = (void *)&g_cli_seed,
            .descript = "64-bit deterministic seed for libdetbus fault injection",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "detbus-trace",
            .name = "path",
            .type = 's',
            .dest = (void *)&g_cli_trace_path,
            .descript = "Output path for Perfetto JSON causal trace",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "detbus-report",
            .name = "path",
            .type = 's',
            .dest = (void *)&g_cli_report_path,
            .descript = "Output path for structured JSON run/failure report",
        },
        {
            .is_mandatory = false,
            .is_switch = false,
            .option = "detbus-script",
            .name = "csv",
            .type = 's',
            .dest = (void *)&g_cli_script,
            .descript = "Comma-separated action IDs to replay deterministically (e.g. 0,0,2,1)",
        },
        ARG_TABLE_ENDMARKER,
    };
    nsi_add_command_line_opts(detbus_args);
}

NATIVE_TASK(detbus_nsi_register_cmdline, PRE_BOOT_1, 100);

static void detbus_nsi_on_exit(void) {
    if (!g_sim) {
        return;
    }
    (void)detbus_nsi_finish(NULL);
    detbus_sim_destroy(g_sim);
    g_sim = NULL;
    detbus_nsi_hw_set_callback(NULL);
}

NATIVE_TASK(detbus_nsi_on_exit, ON_EXIT, 100);

uint64_t detbus_nsi_cli_seed(void) {
    return g_cli_seed;
}

const char *detbus_nsi_cli_trace_path(void) {
    return g_cli_trace_path;
}

const char *detbus_nsi_cli_report_path(void) {
    return g_cli_report_path;
}

const char *detbus_nsi_cli_script(void) {
    return g_cli_script;
}

void detbus_nsi_set_scenario(const detbus_scenario_t *sc) {
    g_scenario = sc;
}

detbus_status_t detbus_nsi_run_scenario(detbus_scenario_t *sc, uint64_t num_steps) {
    if (!sc) {
        return DETBUS_ERR_INVALID_ARG;
    }
    detbus_nsi_set_scenario(sc);
    if (g_cli_script && g_cli_script[0]) {
        static uint32_t script_buf[DETBUS_SCENARIO_MAX_HISTORY];
        size_t count = 0U;
        detbus_status_t st = detbus_script_parse_csv(
            g_cli_script, script_buf, DETBUS_SCENARIO_MAX_HISTORY, &count);
        if (st != DETBUS_OK) {
            if (sc->sim) {
                detbus_sim_fail(sc->sim, st, "invalid --detbus-script='%s'", g_cli_script);
            }
            return st;
        }
        return detbus_scenario_run_script(sc, script_buf, count);
    }
    return detbus_scenario_run(sc, num_steps);
}

detbus_sim_t *detbus_nsi_init(uint64_t seed, const detbus_config_t *cfg) {
    if (g_sim) {
        detbus_sim_destroy(g_sim);
        g_sim = NULL;
    }
    g_scenario = NULL;
    memset(g_irq_bound, 0, sizeof(g_irq_bound));
    memset(g_irq_map, 0, sizeof(g_irq_map));

    detbus_config_t effective = cfg ? *cfg : detbus_config_default();
    if (!cfg) {
        effective.max_steps = 0U;
        effective.livelock_step_limit = 0U;
    }

    uint64_t use_seed = (seed != 0ULL) ? seed : g_cli_seed;
    g_sim = detbus_sim_create(use_seed, &effective);
    if (!g_sim) {
        return NULL;
    }

    detbus_nsi_hw_set_callback(detbus_nsi_event_cb);
    detbus_virq_set_external_sink(detbus_sim_virq(g_sim), detbus_nsi_irq_sink, NULL);
    detbus_nsi_rearm_timer();
    return g_sim;
}

detbus_sim_t *detbus_nsi_sim(void) {
    return g_sim;
}

int detbus_nsi_bind_irq(uint32_t detbus_vec, unsigned int nsi_irq_line) {
    if (detbus_vec >= DETBUS_MAX_IRQ_VECTORS || nsi_irq_line >= N_IRQS) {
        return DETBUS_ERR_INVALID_ARG;
    }
    g_irq_bound[detbus_vec] = true;
    g_irq_map[detbus_vec] = nsi_irq_line;
    return DETBUS_OK;
}

void detbus_nsi_sync_event(void) {
    detbus_nsi_rearm_timer();
}

detbus_status_t detbus_nsi_sync_now(void) {
    if (!g_sim) {
        return DETBUS_ERR_INVALID_ARG;
    }
    uint64_t now_ns = detbus_nsi_hw_now_us() * 1000ULL;
    detbus_status_t st = detbus_sim_step_to_ns(g_sim, now_ns);
    detbus_nsi_rearm_timer();
    return st;
}

detbus_run_result_t detbus_nsi_finish(const char *trace_json_path) {
    if (!g_sim) {
        detbus_run_result_t empty;
        memset(&empty, 0, sizeof(empty));
        empty.status = DETBUS_ERR_INVALID_ARG;
        snprintf(empty.reason, sizeof(empty.reason), "detbus_nsi not initialized");
        return empty;
    }

    (void)detbus_nsi_sync_now();
    detbus_run_result_t res = detbus_sim_result(g_sim);

    const char *path = (trace_json_path && trace_json_path[0]) ? trace_json_path : g_cli_trace_path;
    if (path && path[0]) {
        (void)detbus_trace_export_perfetto(detbus_sim_trace(g_sim), path);
    }

    if (g_cli_report_path && g_cli_report_path[0]) {
        (void)detbus_report_export_json(g_sim, g_scenario, g_cli_report_path);
    }

    return res;
}
