#include "causim/causim.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

typedef struct det_ctx {
    uint64_t hash;
    uint32_t count_a;
    uint32_t count_b;
} det_ctx_t;

static void worker_a(causim_sim_t *sim, void *arg) {
    det_ctx_t *c = (det_ctx_t *)arg;
    for (uint32_t i = 0; i < 20U; ++i) {
        c->hash = c->hash * 1315423911ULL + (i + 1U);
        c->count_a++;
        causim_sim_sleep_ns(sim, 10U + causim_prng_range(causim_sim_prng(sim), 30U));
        causim_sim_mark_progress(sim);
    }
}

static void worker_b(causim_sim_t *sim, void *arg) {
    det_ctx_t *c = (det_ctx_t *)arg;
    for (uint32_t i = 0; i < 20U; ++i) {
        c->hash = c->hash * 2654435761ULL + (i + 100U);
        c->count_b++;
        causim_sim_yield(sim);
        causim_sim_mark_progress(sim);
    }
}

static uint64_t run_det_once(uint64_t seed, uint64_t *out_steps, uint64_t *out_ns) {
    causim_config_t cfg = causim_config_default();
    causim_sim_t *sim = causim_sim_create(seed, &cfg);
    TEST_CHECK(sim != NULL);

    det_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));

    TEST_CHECK(causim_sim_spawn(sim, "A", CAUSIM_AGENT_HOST, worker_a, &ctx, 0U) >= 0);
    TEST_CHECK(causim_sim_spawn(sim, "B", CAUSIM_AGENT_DEVICE, worker_b, &ctx, 0U) >= 0);

    causim_run_result_t res = causim_sim_run(sim);
    TEST_CHECK(res.status == CAUSIM_OK);
    TEST_CHECK(ctx.count_a == 20U && ctx.count_b == 20U);

    *out_steps = res.steps;
    *out_ns = res.now_ns;
    causim_sim_destroy(sim);
    return ctx.hash;
}

static void deadlock_worker(causim_sim_t *sim, void *arg) {
    causim_event_t *ev = (causim_event_t *)arg;
    (void)causim_sim_wait_event(sim, ev, 0U);
}

static void test_determinism(void) {
    uint64_t s1 = 0, t1 = 0, s2 = 0, t2 = 0;
    uint64_t h1 = run_det_once(0xCAFEBABEULL, &s1, &t1);
    uint64_t h2 = run_det_once(0xCAFEBABEULL, &s2, &t2);
    TEST_CHECK(h1 == h2 && s1 == s2 && t1 == t2);

    uint64_t s3 = 0, t3 = 0;
    uint64_t h3 = run_det_once(0xDEADBEEFULL, &s3, &t3);
    TEST_CHECK(h1 != h3);
}

static void test_hard_deadlock(void) {
    causim_config_t cfg = causim_config_default();
    causim_sim_t *sim = causim_sim_create(7U, &cfg);
    TEST_CHECK(sim != NULL);

    causim_event_t ev;
    causim_event_init(&ev);

    TEST_CHECK(causim_sim_spawn(sim, "stuck", CAUSIM_AGENT_HOST, deadlock_worker, &ev, 0U) >= 0);
    causim_run_result_t res = causim_sim_run(sim);
    TEST_CHECK(res.status == CAUSIM_ERR_DEADLOCK);

    causim_sim_destroy(sim);
}

static void timeout_worker(causim_sim_t *sim, void *arg) {
    causim_event_t *ev = (causim_event_t *)arg;
    bool got = causim_sim_wait_event(sim, ev, 500U);
    TEST_CHECK(!got);
    TEST_CHECK(causim_sim_now_ns(sim) >= 500U);
}

static void test_event_timeout(void) {
    causim_config_t cfg = causim_config_default();
    causim_sim_t *sim = causim_sim_create(11U, &cfg);
    TEST_CHECK(sim != NULL);

    causim_event_t ev;
    causim_event_init(&ev);

    TEST_CHECK(causim_sim_spawn(sim, "waiter", CAUSIM_AGENT_HOST, timeout_worker, &ev, 0U) >= 0);
    causim_run_result_t res = causim_sim_run(sim);
    TEST_CHECK(res.status == CAUSIM_OK);

    causim_sim_destroy(sim);
}

int main(void) {
    test_determinism();
    test_hard_deadlock();
    test_event_timeout();
    printf("[test_kernel] ALL PASSED\n");
    return 0;
}
