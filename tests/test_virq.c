#include "detbus/detbus.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

typedef struct irq_test_ctx {
    uint32_t      isr_hits;
    detbus_event_t ev;
} irq_test_ctx_t;

static void test_isr(detbus_sim_t *sim, uint32_t vec, void *arg) {
    (void)vec;
    irq_test_ctx_t *c = (irq_test_ctx_t *)arg;
    c->isr_hits++;
    detbus_sim_signal_event(sim, &c->ev);
}

static void irq_producer(detbus_sim_t *sim, void *arg) {
    (void)arg;
    detbus_virq_t *virq = detbus_sim_virq(sim);
    for (uint32_t i = 0; i < 10U; ++i) {
        detbus_virq_raise(virq, 0U);
        detbus_sim_sleep_ns(sim, 100U);
    }
    detbus_sim_sleep_ns(sim, 500U);
}

static void test_irq_storm_and_drop(void) {
    /* 1. Storm test: 100% storm with burst 2 => delivered > raised */
    {
        detbus_config_t cfg = detbus_config_default();
        detbus_sim_t *sim = detbus_sim_create(55U, &cfg);
        irq_test_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        detbus_event_init(&ctx.ev);

        detbus_irq_fault_cfg_t fcfg = detbus_irq_fault_default();
        fcfg.drop_prob_ppm = 0U;
        fcfg.storm_prob_ppm = 1000000U;
        fcfg.storm_max_burst = 2U;
        detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &fcfg);
        TEST_CHECK(detbus_virq_register(detbus_sim_virq(sim), 0U, test_isr, &ctx) == DETBUS_OK);
        TEST_CHECK(detbus_sim_spawn(sim, "prod", DETBUS_AGENT_DEVICE, irq_producer, &ctx, 0U) >= 0);

        detbus_run_result_t res = detbus_sim_run(sim);
        TEST_CHECK(res.status == DETBUS_OK);

        detbus_irq_stats_t st;
        detbus_virq_get_stats(detbus_sim_virq(sim), &st);
        TEST_CHECK(st.raised == 10U);
        TEST_CHECK(st.dropped == 0U);
        TEST_CHECK(st.storm_injected >= 10U);
        TEST_CHECK(ctx.isr_hits == st.delivered);
        TEST_CHECK(ctx.isr_hits > 10U);
        detbus_sim_destroy(sim);
    }

    /* 2. Drop test: 100% drop => 0 delivered */
    {
        detbus_config_t cfg = detbus_config_default();
        detbus_sim_t *sim = detbus_sim_create(55U, &cfg);
        irq_test_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        detbus_event_init(&ctx.ev);

        detbus_irq_fault_cfg_t fcfg = detbus_irq_fault_default();
        fcfg.drop_prob_ppm = 1000000U;
        detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &fcfg);
        TEST_CHECK(detbus_virq_register(detbus_sim_virq(sim), 0U, test_isr, &ctx) == DETBUS_OK);
        TEST_CHECK(detbus_sim_spawn(sim, "prod", DETBUS_AGENT_DEVICE, irq_producer, &ctx, 0U) >= 0);

        detbus_run_result_t res = detbus_sim_run(sim);
        TEST_CHECK(res.status == DETBUS_OK);

        detbus_irq_stats_t st;
        detbus_virq_get_stats(detbus_sim_virq(sim), &st);
        TEST_CHECK(st.raised == 10U);
        TEST_CHECK(st.dropped == 10U);
        TEST_CHECK(st.delivered == 0U);
        TEST_CHECK(ctx.isr_hits == 0U);
        detbus_sim_destroy(sim);
    }
}

int main(void) {
    test_irq_storm_and_drop();
    printf("[test_virq] ALL PASSED\n");
    return 0;
}
