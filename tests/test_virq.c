#include "causim/causim.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

typedef struct irq_test_ctx {
    uint32_t      isr_hits;
    causim_event_t ev;
} irq_test_ctx_t;

static void test_isr(causim_sim_t *sim, uint32_t vec, void *arg) {
    (void)vec;
    irq_test_ctx_t *c = (irq_test_ctx_t *)arg;
    c->isr_hits++;
    causim_sim_signal_event(sim, &c->ev);
}

static void irq_producer(causim_sim_t *sim, void *arg) {
    (void)arg;
    causim_virq_t *virq = causim_sim_virq(sim);
    for (uint32_t i = 0; i < 10U; ++i) {
        causim_virq_raise(virq, 0U);
        causim_sim_sleep_ns(sim, 100U);
    }
    causim_sim_sleep_ns(sim, 500U);
}

static void test_irq_storm_and_drop(void) {
    /* 1. Storm test: 100% storm with burst 2 => delivered > raised */
    {
        causim_config_t cfg = causim_config_default();
        causim_sim_t *sim = causim_sim_create(55U, &cfg);
        irq_test_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        causim_event_init(&ctx.ev);

        causim_irq_fault_cfg_t fcfg = causim_irq_fault_default();
        fcfg.drop_prob_ppm = 0U;
        fcfg.storm_prob_ppm = 1000000U;
        fcfg.storm_max_burst = 2U;
        causim_virq_set_fault_cfg(causim_sim_virq(sim), &fcfg);
        TEST_CHECK(causim_virq_register(causim_sim_virq(sim), 0U, test_isr, &ctx) == CAUSIM_OK);
        TEST_CHECK(causim_sim_spawn(sim, "prod", CAUSIM_AGENT_DEVICE, irq_producer, &ctx, 0U) >= 0);

        causim_run_result_t res = causim_sim_run(sim);
        TEST_CHECK(res.status == CAUSIM_OK);

        causim_irq_stats_t st;
        causim_virq_get_stats(causim_sim_virq(sim), &st);
        TEST_CHECK(st.raised == 10U);
        TEST_CHECK(st.dropped == 0U);
        TEST_CHECK(st.storm_injected >= 10U);
        TEST_CHECK(ctx.isr_hits == st.delivered);
        TEST_CHECK(ctx.isr_hits > 10U);
        causim_sim_destroy(sim);
    }

    /* 2. Drop test: 100% drop => 0 delivered */
    {
        causim_config_t cfg = causim_config_default();
        causim_sim_t *sim = causim_sim_create(55U, &cfg);
        irq_test_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        causim_event_init(&ctx.ev);

        causim_irq_fault_cfg_t fcfg = causim_irq_fault_default();
        fcfg.drop_prob_ppm = 1000000U;
        causim_virq_set_fault_cfg(causim_sim_virq(sim), &fcfg);
        TEST_CHECK(causim_virq_register(causim_sim_virq(sim), 0U, test_isr, &ctx) == CAUSIM_OK);
        TEST_CHECK(causim_sim_spawn(sim, "prod", CAUSIM_AGENT_DEVICE, irq_producer, &ctx, 0U) >= 0);

        causim_run_result_t res = causim_sim_run(sim);
        TEST_CHECK(res.status == CAUSIM_OK);

        causim_irq_stats_t st;
        causim_virq_get_stats(causim_sim_virq(sim), &st);
        TEST_CHECK(st.raised == 10U);
        TEST_CHECK(st.dropped == 10U);
        TEST_CHECK(st.delivered == 0U);
        TEST_CHECK(ctx.isr_hits == 0U);
        causim_sim_destroy(sim);
    }
}

int main(void) {
    test_irq_storm_and_drop();
    printf("[test_virq] ALL PASSED\n");
    return 0;
}
