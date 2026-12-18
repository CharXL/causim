/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Upstream Zephyr native_sim/native/64 reference demo for causim.
 *
 * Exercises 100% real Zephyr primitives (k_mem_slab, k_fifo, k_work,
 * IRQ_CONNECT) under adversarial virtual IRQ faults (delay/drop/storm),
 * weighted random scenarios (causim_scenario), reusable oracles
 * (causim_pool_oracle), structured JSON reports (--causim-report), and
 * Delta-Debugging script replay (--causim-script + tools/shrink_runner.py).
 *
 * Select mode via CAUSIM_DEMO_MODE env var:
 *   clean      - Reserves 1 critical slot in shared k_mem_slab (100% PASS)
 *   bug_starve - Low-priority burst starves critical event (caught & shrinkable)
 */

#include <zephyr/kernel.h>
#include <zephyr/irq.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "causim_nsi.h"

#define DEMO_POOL_CAP      4U
#define DEMO_CRIT_RESERVE  1U
#define DEMO_NSI_IRQ_LINE  20U
#define DEMO_CAUSIM_VEC    0U

struct demo_evt {
    void               *fifo_reserved;
    uint64_t            id;
    causim_pool_class_t pclass;
    uint32_t            payload;
};

K_MEM_SLAB_DEFINE_STATIC(demo_evt_slab, sizeof(struct demo_evt), DEMO_POOL_CAP, 8);
K_FIFO_DEFINE(demo_rx_fifo);

typedef struct demo_ctx {
    causim_pool_oracle_t pool;
    causim_fault_gate_t  stall_gate;
    bool                 bug_starve;
    bool                 consumer_stalled;
    uint32_t             low_in_use;
    uint32_t             irq_fires;
    uint64_t             next_id;
} demo_ctx_t;

static demo_ctx_t g_ctx;

static void demo_drain_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    if (g_ctx.consumer_stalled) {
        return;
    }
    struct demo_evt *ev = (struct demo_evt *)k_fifo_get(&demo_rx_fifo, K_NO_WAIT);
    if (!ev) {
        return;
    }
    uint64_t id = ev->id;
    if (ev->pclass == CAUSIM_POOL_LOW && g_ctx.low_in_use > 0U) {
        g_ctx.low_in_use--;
    }
    k_mem_slab_free(&demo_evt_slab, (void *)ev);
    (void)causim_pool_oracle_on_free(&g_ctx.pool, causim_nsi_sim(), id);
}

K_WORK_DEFINE(demo_drain_work, demo_drain_work_handler);

static void demo_irq_isr(const void *arg) {
    ARG_UNUSED(arg);
    g_ctx.irq_fires++;
    (void)k_work_submit(&demo_drain_work);
}

static bool submit_event(causim_sim_t *sim, causim_pool_class_t pclass) {
    uint64_t id = ++g_ctx.next_id;
    struct demo_evt *ev = NULL;

    /* Clean mode reserves DEMO_CRIT_RESERVE slots so low-prio traffic never starves critical! */
    bool blocked_by_quota =
        (!g_ctx.bug_starve && pclass == CAUSIM_POOL_LOW &&
         g_ctx.low_in_use >= (DEMO_POOL_CAP - DEMO_CRIT_RESERVE));

    bool ok = false;
    if (!blocked_by_quota && k_mem_slab_alloc(&demo_evt_slab, (void **)&ev, K_NO_WAIT) == 0) {
        ev->id = id;
        ev->pclass = pclass;
        ev->payload = (uint32_t)(id ^ 0x5A5A0000ULL);
        if (pclass == CAUSIM_POOL_LOW) {
            g_ctx.low_in_use++;
        }
        k_fifo_put(&demo_rx_fifo, ev);
        ok = true;
    }

    if (!causim_pool_oracle_on_alloc(&g_ctx.pool, sim, id, pclass, ok)) {
        return false;
    }

    /* Notify consumer via hostile causim_virq -> native_sim IRQ line 20 */
    if (ok && !g_ctx.consumer_stalled) {
        causim_virq_raise(causim_sim_virq(sim), DEMO_CAUSIM_VEC);
        causim_nsi_sync_event();
    }
    return ok;
}

static bool can_stall(causim_sim_t *sim, void *ctx) {
    ARG_UNUSED(sim);
    return !((demo_ctx_t *)ctx)->consumer_stalled;
}

static bool can_resume(causim_sim_t *sim, void *ctx) {
    ARG_UNUSED(sim);
    return ((demo_ctx_t *)ctx)->consumer_stalled;
}

static void act_emit_low(causim_sim_t *sim, uint64_t step, void *ctx) {
    ARG_UNUSED(step);
    ARG_UNUSED(ctx);
    (void)submit_event(sim, CAUSIM_POOL_LOW);
}

static void act_emit_crit(causim_sim_t *sim, uint64_t step, void *ctx) {
    ARG_UNUSED(step);
    ARG_UNUSED(ctx);
    (void)submit_event(sim, CAUSIM_POOL_CRITICAL);
}

static void act_drain_one(causim_sim_t *sim, uint64_t step, void *ctx) {
    ARG_UNUSED(sim);
    ARG_UNUSED(step);
    ARG_UNUSED(ctx);
    if (!g_ctx.consumer_stalled) {
        (void)k_work_submit(&demo_drain_work);
    }
}

static void act_stall(causim_sim_t *sim, uint64_t step, void *ctx) {
    ARG_UNUSED(step);
    demo_ctx_t *c = (demo_ctx_t *)ctx;
    if (causim_fault_gate_should_fire(&c->stall_gate, sim)) {
        c->consumer_stalled = true;
    }
}

static void act_resume(causim_sim_t *sim, uint64_t step, void *ctx) {
    ARG_UNUSED(sim);
    ARG_UNUSED(step);
    demo_ctx_t *c = (demo_ctx_t *)ctx;
    c->consumer_stalled = false;
    (void)k_work_submit(&demo_drain_work);
}

static void on_step_advance(causim_sim_t *sim, uint64_t step, void *ctx) {
    ARG_UNUSED(sim);
    ARG_UNUSED(step);
    ARG_UNUSED(ctx);
    k_sleep(K_USEC(100));
    (void)causim_nsi_sync_now();
}

int main(void) {
    memset(&g_ctx, 0, sizeof(g_ctx));
    const char *mode = getenv("CAUSIM_DEMO_MODE");
    g_ctx.bug_starve = (mode && strcmp(mode, "bug_starve") == 0);

    causim_sim_t *sim = causim_nsi_init(0ULL, NULL);
    if (!sim) {
        fprintf(stderr, "[zephyr_nsi_demo] causim_nsi_init failed\n");
        exit(2);
    }

    IRQ_CONNECT(DEMO_NSI_IRQ_LINE, 0, demo_irq_isr, NULL, 0);
    irq_enable(DEMO_NSI_IRQ_LINE);
    (void)causim_nsi_bind_irq(DEMO_CAUSIM_VEC, DEMO_NSI_IRQ_LINE);

    causim_irq_fault_cfg_t ic = causim_irq_fault_default();
    ic.delay_min_ns = 10000ULL;
    ic.delay_max_ns = 40000ULL;
    ic.drop_prob_ppm = 200000U;  /* 20% IRQ drops */
    ic.storm_prob_ppm = 150000U; /* 15% IRQ storms */
    causim_virq_set_fault_cfg(causim_sim_virq(sim), &ic);

    causim_pool_oracle_init(&g_ctx.pool, "demo_evt_slab", DEMO_POOL_CAP, DEMO_CRIT_RESERVE);
    (void)causim_pool_oracle_attach(&g_ctx.pool, sim);
    causim_fault_gate_init_prob(&g_ctx.stall_gate, "consumer_stall", 1000000U, 0ULL, 0ULL);

    static causim_scenario_t sc;
    causim_scenario_init(&sc, sim, g_ctx.bug_starve ? "nsi_bug_starve" : "nsi_clean");
    (void)causim_scenario_attach_gate(&sc, &g_ctx.stall_gate);
    causim_scenario_set_step_hook(&sc, on_step_advance, &g_ctx);

    causim_scenario_action_cfg_t a0 = {"emit_low",   55U, 0U, false, NULL,       act_emit_low,  &g_ctx};
    causim_scenario_action_cfg_t a1 = {"emit_crit",  20U, 0U, false, NULL,       act_emit_crit, &g_ctx};
    causim_scenario_action_cfg_t a2 = {"drain_one",  35U, 0U, false, NULL,       act_drain_one, &g_ctx};
    causim_scenario_action_cfg_t a3 = {"stall_rx",   15U, 3U, true,  can_stall,  act_stall,     &g_ctx};
    causim_scenario_action_cfg_t a4 = {"resume_rx",  15U, 2U, false, can_resume, act_resume,    &g_ctx};

    (void)causim_scenario_add_action(&sc, &a0);
    (void)causim_scenario_add_action(&sc, &a1);
    (void)causim_scenario_add_action(&sc, &a2);
    (void)causim_scenario_add_action(&sc, &a3);
    (void)causim_scenario_add_action(&sc, &a4);

    /* Automatically replays --causim-script if provided, else runs 120 random steps */
    (void)causim_nsi_run_scenario(&sc, 120ULL);

    /* Clean drain before exiting when simulation passed */
    if (!causim_sim_is_failed(sim)) {
        g_ctx.consumer_stalled = false;
        for (int i = 0; i < 16 && g_ctx.pool.active_total > 0U; ++i) {
            (void)k_work_submit(&demo_drain_work);
            k_sleep(K_USEC(100));
        }
        (void)causim_pool_oracle_assert_drained(&g_ctx.pool, sim);
    }

    causim_run_result_t res = causim_nsi_finish(NULL);
    if (res.status != CAUSIM_OK) {
        fprintf(stderr, "[zephyr_nsi_demo] FAIL seed=%llu mode=%s reason=%s\n",
                (unsigned long long)res.seed,
                g_ctx.bug_starve ? "bug_starve" : "clean",
                res.reason);
        exit(1);
    }

    printf("[zephyr_nsi_demo] PASS seed=%llu mode=%s irq_fires=%u peak_pool=%zu\n",
           (unsigned long long)res.seed,
           g_ctx.bug_starve ? "bug_starve" : "clean",
           g_ctx.irq_fires,
           g_ctx.pool.peak_total);
    exit(0);
}
