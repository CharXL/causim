#include "causim/causim.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

static causim_sim_t *make_external_sim(uint64_t seed) {
    causim_config_t cfg = causim_config_default();
    cfg.max_steps = 0U;
    cfg.livelock_step_limit = 0U;
    causim_sim_t *sim = causim_sim_create(seed, &cfg);
    TEST_CHECK(sim != NULL);
    return sim;
}

static void test_fault_gates(void) {
    causim_sim_t *sim1 = make_external_sim(42ULL);
    causim_sim_t *sim2 = make_external_sim(42ULL);

    /* OFF mode */
    causim_fault_gate_t g_off;
    causim_fault_gate_init_off(&g_off, "off_gate");
    for (int i = 0; i < 20; ++i) {
        TEST_CHECK(!causim_fault_gate_should_fire(&g_off, sim1));
    }
    TEST_CHECK(g_off.calls == 20ULL && g_off.hits == 0ULL);

    /* ONESHOT with burst */
    causim_fault_gate_t g_one;
    causim_fault_gate_init_oneshot(&g_one, "oneshot_eagain", 3ULL, 2ULL);
    bool expected_one[7] = {false, false, false, true, true, false, false};
    for (int i = 0; i < 7; ++i) {
        TEST_CHECK(causim_fault_gate_should_fire(&g_one, sim1) == expected_one[i]);
    }
    TEST_CHECK(g_one.hits == 2ULL);

    /* PERIODIC with max_hits */
    causim_fault_gate_t g_per;
    causim_fault_gate_init_periodic(&g_per, "every_3", 3ULL, 2ULL);
    bool expected_per[10] = {false, false, true, false, false, true, false, false, false, false};
    for (int i = 0; i < 10; ++i) {
        TEST_CHECK(causim_fault_gate_should_fire(&g_per, sim1) == expected_per[i]);
    }
    TEST_CHECK(g_per.hits == 2ULL);

    /* MASK64 */
    causim_fault_gate_t g_mask;
    causim_fault_gate_init_mask64(&g_mask, "script_mask", (1ULL << 1) | (1ULL << 4));
    for (int i = 0; i < 8; ++i) {
        bool exp = (i == 1 || i == 4);
        TEST_CHECK(causim_fault_gate_should_fire(&g_mask, sim1) == exp);
    }
    TEST_CHECK(g_mask.fired_mask64 == ((1ULL << 1) | (1ULL << 4)));

    /* PROB_PPM determinism + cooldown + max_hits */
    causim_fault_gate_t gp1, gp2;
    causim_fault_gate_init_prob(&gp1, "prob_drop", 500000U, 5ULL, 2ULL);
    causim_fault_gate_init_prob(&gp2, "prob_drop", 500000U, 5ULL, 2ULL);
    for (int i = 0; i < 64; ++i) {
        bool r1 = causim_fault_gate_should_fire(&gp1, sim1);
        bool r2 = causim_fault_gate_should_fire(&gp2, sim2);
        TEST_CHECK(r1 == r2);
    }
    TEST_CHECK(gp1.hits <= 5ULL);
    TEST_CHECK(gp1.hits == gp2.hits);

    causim_sim_destroy(sim1);
    causim_sim_destroy(sim2);
}

static void test_pair_tracker(void) {
    /* 1. Clean reconciliation + late reply allowed after cancel */
    causim_sim_t *sim = make_external_sim(100ULL);
    causim_pair_tracker_t tr;
    causim_pair_tracker_init(&tr, "ipc_req", 16U, true);
    TEST_CHECK(causim_pair_tracker_attach(&tr, sim) == CAUSIM_OK);

    const char *msg1 = "hello_query";
    uint64_t h1 = causim_fnv1a64(msg1, strlen(msg1));
    TEST_CHECK(causim_pair_send(&tr, sim, 1ULL, 0U, 0x10U, h1, 5000ULL));
    TEST_CHECK(causim_sim_step_to_ns(sim, 2000ULL) == CAUSIM_OK);
    TEST_CHECK(causim_pair_recv(&tr, sim, 1ULL, 0U, 0x10U, h1));

    /* Cancel an in-flight request and accept its late reply cleanly */
    TEST_CHECK(causim_pair_send(&tr, sim, 2ULL, 1U, 0x20U, h1, 1000ULL));
    TEST_CHECK(causim_pair_cancel(&tr, sim, 2ULL));
    TEST_CHECK(causim_pair_recv(&tr, sim, 2ULL, 1U, 0x20U, h1));
    TEST_CHECK(tr.total_late_replies == 1ULL);
    TEST_CHECK(causim_pair_assert_drained(&tr, sim));
    TEST_CHECK(!causim_sim_is_failed(sim));
    causim_sim_destroy(sim);

    /* 2. Cross-talk detection */
    sim = make_external_sim(101ULL);
    causim_pair_tracker_init(&tr, "ipc_req", 16U, false);
    TEST_CHECK(causim_pair_send(&tr, sim, 10ULL, 1U, 0xAAU, 0x1234ULL, 0ULL));
    TEST_CHECK(!causim_pair_recv(&tr, sim, 10ULL, 2U, 0xAAU, 0x1234ULL));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "cross-talk") != NULL);
    causim_sim_destroy(sim);

    /* 3. Payload corruption detection */
    sim = make_external_sim(102ULL);
    causim_pair_tracker_init(&tr, "ipc_req", 16U, false);
    TEST_CHECK(causim_pair_send(&tr, sim, 11ULL, 0U, 1U, 0xCAFEULL, 0ULL));
    TEST_CHECK(!causim_pair_recv(&tr, sim, 11ULL, 0U, 1U, 0xBAD0ULL));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "corruption") != NULL);
    causim_sim_destroy(sim);

    /* 4. Timeout invariant catches hung request */
    sim = make_external_sim(103ULL);
    causim_pair_tracker_init(&tr, "ipc_req", 16U, false);
    TEST_CHECK(causim_pair_tracker_attach(&tr, sim) == CAUSIM_OK);
    TEST_CHECK(causim_pair_send(&tr, sim, 12ULL, 0U, 1U, 0x1ULL, 500ULL));
    TEST_CHECK(causim_sim_step_to_ns(sim, 600ULL) != CAUSIM_OK);
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "timeout") != NULL);
    causim_sim_destroy(sim);
}

static void test_ring_oracle(void) {
    /* 1. Strict ring wrap-around 4x */
    causim_sim_t *sim = make_external_sim(200ULL);
    causim_ring_oracle_t ro;
    causim_ring_oracle_init(&ro, "sq_ring", 8U, false);

    for (uint64_t seq = 1ULL; seq <= 32ULL; ++seq) {
        TEST_CHECK(causim_ring_oracle_push(&ro, sim, seq, seq * 31ULL));
        if ((seq % 4ULL) == 0ULL) {
            for (uint64_t k = seq - 3ULL; k <= seq; ++k) {
                TEST_CHECK(causim_ring_oracle_pop(&ro, sim, k, k * 31ULL));
            }
        }
    }
    TEST_CHECK(causim_ring_oracle_wraps(&ro) == 4ULL);
    TEST_CHECK(causim_ring_oracle_assert_drained(&ro, sim));
    TEST_CHECK(!causim_sim_is_failed(sim));
    causim_sim_destroy(sim);

    /* 2. Overwrite log-ring accounts for overwritten oldest items */
    sim = make_external_sim(201ULL);
    causim_ring_oracle_init(&ro, "log_ring", 4U, true);
    for (uint64_t seq = 1ULL; seq <= 10ULL; ++seq) {
        TEST_CHECK(causim_ring_oracle_push(&ro, sim, seq, seq));
    }
    TEST_CHECK(ro.total_overwritten == 6ULL);
    for (uint64_t seq = 7ULL; seq <= 10ULL; ++seq) {
        TEST_CHECK(causim_ring_oracle_pop(&ro, sim, seq, seq));
    }
    TEST_CHECK(causim_ring_oracle_assert_drained(&ro, sim));
    TEST_CHECK(!causim_sim_is_failed(sim));
    causim_sim_destroy(sim);

    /* 3. Strict mode catches silent out-of-order pop */
    sim = make_external_sim(202ULL);
    causim_ring_oracle_init(&ro, "sq_ring", 4U, false);
    TEST_CHECK(causim_ring_oracle_push(&ro, sim, 1ULL, 100ULL));
    TEST_CHECK(causim_ring_oracle_push(&ro, sim, 2ULL, 200ULL));
    TEST_CHECK(!causim_ring_oracle_pop(&ro, sim, 2ULL, 200ULL));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "FIFO order mismatch") != NULL);
    causim_sim_destroy(sim);
}

static void test_pool_oracle(void) {
    /* 1. Critical starvation caught when low-prio traffic fills shared pool */
    causim_sim_t *sim = make_external_sim(300ULL);
    causim_pool_oracle_t po;
    causim_pool_oracle_init(&po, "event_pool", 4U, 1U);
    TEST_CHECK(causim_pool_oracle_attach(&po, sim) == CAUSIM_OK);

    for (uint64_t id = 1ULL; id <= 4ULL; ++id) {
        TEST_CHECK(causim_pool_oracle_on_alloc(&po, sim, id, CAUSIM_POOL_LOW, true));
    }
    /* Low-prio drop is expected when full */
    TEST_CHECK(causim_pool_oracle_on_alloc(&po, sim, 5ULL, CAUSIM_POOL_LOW, false));
    TEST_CHECK(!causim_sim_is_failed(sim));
    /* Critical drop while crit_active == 0 < reserve == 1 MUST fail */
    TEST_CHECK(!causim_pool_oracle_on_alloc(&po, sim, 99ULL, CAUSIM_POOL_CRITICAL, false));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "STARVED") != NULL);
    causim_sim_destroy(sim);

    /* 2. Double-free detection */
    sim = make_external_sim(301ULL);
    causim_pool_oracle_init(&po, "buf_pool", 4U, 0U);
    TEST_CHECK(causim_pool_oracle_on_alloc(&po, sim, 7ULL, CAUSIM_POOL_NORMAL, true));
    TEST_CHECK(causim_pool_oracle_on_free(&po, sim, 7ULL));
    TEST_CHECK(!causim_pool_oracle_on_free(&po, sim, 7ULL));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "double-free") != NULL);
    causim_sim_destroy(sim);

    /* 3. Leak at drain */
    sim = make_external_sim(302ULL);
    causim_pool_oracle_init(&po, "buf_pool", 4U, 0U);
    TEST_CHECK(causim_pool_oracle_on_alloc(&po, sim, 1ULL, CAUSIM_POOL_NORMAL, true));
    TEST_CHECK(!causim_pool_oracle_assert_drained(&po, sim));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "leak") != NULL);
    causim_sim_destroy(sim);
}

static void test_poison_and_canary(void) {
    /* 1. Poison leak caught */
    causim_sim_t *sim = make_external_sim(400ULL);
    uint8_t buf[32];
    causim_poison_fill_u32(buf, sizeof(buf), 0xDEADBEEFU);
    /* Overwrite only first 16 bytes, leaving stale poison in tail */
    memset(buf, 0x11, 16U);
    TEST_CHECK(!causim_poison_check_no_u32(sim, "xid_body", buf, sizeof(buf), 0xDEADBEEFU));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "0xdeadbeef") != NULL);
    causim_sim_destroy(sim);

    /* 2. Clean overwrite passes */
    sim = make_external_sim(401ULL);
    memset(buf, 0x00, sizeof(buf));
    TEST_CHECK(causim_poison_check_no_u32(sim, "xid_body", buf, sizeof(buf), 0xDEADBEEFU));
    TEST_CHECK(!causim_sim_is_failed(sim));
    causim_sim_destroy(sim);

    /* 3. Canary guard catches 1-byte trailing OOB write */
    sim = make_external_sim(402ULL);
    uint8_t arena[16 + 64 + 16];
    causim_canary_guard_t cg;
    causim_canary_init(&cg, "bulk_buf", arena, 16U, 64U, 0xA5U);
    uint8_t *payload = (uint8_t *)causim_canary_payload(&cg);
    memset(payload, 0x5AU, 64U);
    TEST_CHECK(causim_canary_verify(&cg, sim));
    /* Corrupt 1 byte past end */
    payload[64] = 0x00U;
    TEST_CHECK(!causim_canary_verify(&cg, sim));
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "trailing guard corrupted") != NULL);
    causim_sim_destroy(sim);
}

static void test_liveness_oracle(void) {
    /* 1. Healthy isolation: ch0 stalled intentionally, ch1 keeps beating -> PASS */
    causim_sim_t *sim = make_external_sim(500ULL);
    causim_liveness_oracle_t lo;
    causim_liveness_init(&lo, "vf_isolation");
    int vf0 = causim_liveness_register(&lo, sim, "vf0", 1000ULL);
    int vf1 = causim_liveness_register(&lo, sim, "vf1", 1000ULL);
    TEST_CHECK(vf0 >= 0 && vf1 >= 0);
    TEST_CHECK(causim_liveness_attach(&lo, sim) == CAUSIM_OK);

    causim_liveness_set_stalled(&lo, sim, vf0, true);
    for (uint64_t t = 500ULL; t <= 3000ULL; t += 500ULL) {
        TEST_CHECK(causim_sim_step_to_ns(sim, t) == CAUSIM_OK);
        causim_liveness_beat(&lo, sim, vf1, 1ULL);
    }
    TEST_CHECK(!causim_sim_is_failed(sim));
    causim_sim_destroy(sim);

    /* 2. Head-of-line blocking: ch0 stalled freezes ch1 -> FAIL */
    sim = make_external_sim(501ULL);
    causim_liveness_init(&lo, "vf_isolation");
    vf0 = causim_liveness_register(&lo, sim, "vf0", 1000ULL);
    vf1 = causim_liveness_register(&lo, sim, "vf1", 1000ULL);
    TEST_CHECK(causim_liveness_attach(&lo, sim) == CAUSIM_OK);

    causim_liveness_set_stalled(&lo, sim, vf0, true);
    TEST_CHECK(causim_sim_step_to_ns(sim, 1500ULL) != CAUSIM_OK);
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(strstr(causim_sim_result(sim).reason, "'vf1' starved") != NULL);
    causim_sim_destroy(sim);
}

/* ---- Scenario Engine + Script Replay + Structured JSON Report test ---- */

typedef struct demo_sc_state {
    causim_pool_oracle_t  pool;
    causim_fault_gate_t   stall_gate;
    uint64_t              next_id;
    uint64_t              now_ns;
    bool                  consumer_stalled;
    uint64_t              active_ids[8];
    size_t                active_count;
} demo_sc_state_t;

static bool can_stall(causim_sim_t *sim, void *ctx) {
    (void)sim;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    return !st->consumer_stalled;
}

static bool can_resume(causim_sim_t *sim, void *ctx) {
    (void)sim;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    return st->consumer_stalled;
}

static void act_emit_low(causim_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    uint64_t id = ++st->next_id;
    bool ok = (st->active_count < 4U);
    if (ok) {
        st->active_ids[st->active_count++] = id;
    }
    (void)causim_pool_oracle_on_alloc(&st->pool, sim, id, CAUSIM_POOL_LOW, ok);
}

static void act_emit_crit(causim_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    uint64_t id = ++st->next_id;
    /* Deliberate shared-pool bug: critical shares the same 4 slots with low! */
    bool ok = (st->active_count < 4U);
    if (ok) {
        st->active_ids[st->active_count++] = id;
    }
    (void)causim_pool_oracle_on_alloc(&st->pool, sim, id, CAUSIM_POOL_CRITICAL, ok);
}

static void act_drain_one(causim_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    if (st->consumer_stalled || st->active_count == 0U) {
        return;
    }
    uint64_t id = st->active_ids[--st->active_count];
    (void)causim_pool_oracle_on_free(&st->pool, sim, id);
}

static void act_stall(causim_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    if (causim_fault_gate_should_fire(&st->stall_gate, sim)) {
        st->consumer_stalled = true;
    }
}

static void act_resume(causim_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)sim;
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    st->consumer_stalled = false;
}

static void on_sc_step(causim_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    st->now_ns += 100ULL;
    (void)causim_sim_step_to_ns(sim, st->now_ns);
}

static void setup_demo_scenario(causim_sim_t *sim, causim_scenario_t *sc, demo_sc_state_t *st) {
    memset(st, 0, sizeof(*st));
    causim_pool_oracle_init(&st->pool, "shared_xid_pool", 4U, 1U);
    causim_fault_gate_init_prob(&st->stall_gate, "consumer_stall", 1000000U, 0ULL, 0ULL);

    causim_scenario_init(sc, sim, "shared_pool_chaos");
    TEST_CHECK(causim_scenario_attach_gate(sc, &st->stall_gate) == CAUSIM_OK);
    causim_scenario_set_step_hook(sc, on_sc_step, st);

    causim_scenario_action_cfg_t a0 = {"emit_low", 50U, 0U, false, NULL, act_emit_low, st};
    causim_scenario_action_cfg_t a1 = {"emit_crit", 20U, 0U, false, NULL, act_emit_crit, st};
    causim_scenario_action_cfg_t a2 = {"drain_one", 35U, 0U, false, NULL, act_drain_one, st};
    causim_scenario_action_cfg_t a3 = {"stall_consumer", 15U, 3U, true, can_stall, act_stall, st};
    causim_scenario_action_cfg_t a4 = {"resume_consumer", 10U, 2U, false, can_resume, act_resume, st};

    TEST_CHECK(causim_scenario_add_action(sc, &a0) == 0);
    TEST_CHECK(causim_scenario_add_action(sc, &a1) == 1);
    TEST_CHECK(causim_scenario_add_action(sc, &a2) == 2);
    TEST_CHECK(causim_scenario_add_action(sc, &a3) == 3);
    TEST_CHECK(causim_scenario_add_action(sc, &a4) == 4);
}

static void test_scenario_and_json_report(void) {
    /* 1. Randomized run catches shared-pool critical starvation */
    causim_sim_t *sim = make_external_sim(777ULL);
    causim_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);

    causim_status_t rc = causim_scenario_run(&sc, 200ULL);
    TEST_CHECK(rc == CAUSIM_ERR_INVARIANT);
    TEST_CHECK(causim_sim_is_failed(sim));
    TEST_CHECK(sc.history_count > 0U);

    /* Export structured JSON failure report and verify contents */
    const char *report_path = "/tmp/causim_test_report.json";
    TEST_CHECK(causim_report_export_json(sim, &sc, report_path) == CAUSIM_OK);

    FILE *fp = fopen(report_path, "r");
    TEST_CHECK(fp != NULL);
    char buf[8192];
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, fp);
    fclose(fp);
    buf[n] = '\0';

    TEST_CHECK(strstr(buf, "\"schema\": \"causim.report.v1\"") != NULL);
    TEST_CHECK(strstr(buf, "\"passed\": false") != NULL);
    TEST_CHECK(strstr(buf, "\"scenario\": {") != NULL);
    TEST_CHECK(strstr(buf, "\"action_script\": [") != NULL);
    TEST_CHECK(strstr(buf, "\"fault_gates\": [") != NULL);
    TEST_CHECK(strstr(buf, "STARVED") != NULL);

    /* 2. Deterministic replay via causim_scenario_run_script reproduces identically */
    uint32_t saved_script[CAUSIM_SCENARIO_MAX_HISTORY];
    size_t saved_len = sc.history_count;
    for (size_t i = 0U; i < saved_len; ++i) {
        saved_script[i] = sc.history[i].action_id;
    }
    causim_sim_destroy(sim);

    /* Replay exact recorded script on a fresh sim -> MUST fail at the exact same step */
    sim = make_external_sim(1ULL); /* Note: different seed! Script drives determinism! */
    setup_demo_scenario(sim, &sc, &st);
    rc = causim_scenario_run_script(&sc, saved_script, saved_len);
    TEST_CHECK(rc == CAUSIM_ERR_INVARIANT);
    TEST_CHECK(sc.total_steps_executed == saved_len);
    causim_sim_destroy(sim);

    /* 3. Minimal shrunk script [0,0,0,0,1] reproduces the exact bug in 5 steps! */
    const uint32_t minimal_script[] = {0U, 0U, 0U, 0U, 1U};
    sim = make_external_sim(1ULL);
    setup_demo_scenario(sim, &sc, &st);
    rc = causim_scenario_run_script(&sc, minimal_script, 5U);
    TEST_CHECK(rc == CAUSIM_ERR_INVARIANT);
    TEST_CHECK(sc.total_steps_executed == 5U);
    causim_sim_destroy(sim);
}

static bool replay_demo_script_fails(const uint32_t *script, size_t len, void *ctx) {
    (void)ctx;
    causim_sim_t *sim = make_external_sim(1ULL);
    causim_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);
    causim_status_t rc = causim_scenario_run_script(&sc, script, len);
    bool failed = (rc == CAUSIM_ERR_INVARIANT) &&
                  (strstr(causim_sim_result(sim).reason, "STARVED") != NULL);
    causim_sim_destroy(sim);
    return failed;
}

static bool mask64_two_bit_bug(uint64_t mask, void *ctx) {
    (void)ctx;
    /* Synthetic 2-fault interaction bug: fails iff both call #7 and call #19 inject faults */
    const uint64_t need = (1ULL << 7) | (1ULL << 19);
    return (mask & need) == need;
}

static void test_shrinkers_and_csv_parser(void) {
    /* 1. CSV script parser */
    uint32_t parsed[16];
    size_t n = 0U;
    TEST_CHECK(causim_script_parse_csv("0, 0, 2, 1", parsed, 16U, &n) == CAUSIM_OK);
    TEST_CHECK(n == 4U && parsed[0] == 0U && parsed[1] == 0U && parsed[2] == 2U && parsed[3] == 1U);
    TEST_CHECK(causim_script_parse_csv("[3,4]", parsed, 16U, &n) == CAUSIM_OK);
    TEST_CHECK(n == 2U && parsed[0] == 3U && parsed[1] == 4U);
    TEST_CHECK(causim_script_parse_csv("", parsed, 16U, &n) == CAUSIM_OK && n == 0U);
    TEST_CHECK(causim_script_parse_csv("0,abc,1", parsed, 16U, &n) == CAUSIM_ERR_INVALID_ARG);

    /* 2. Action-script Delta Debugging shrinks 60 noisy steps -> exact 5 steps [0,0,0,0,1] */
    uint32_t noisy[60];
    for (size_t i = 0U; i < 40U; ++i) {
        noisy[i] = (i % 3U == 0U) ? 2U : ((i % 3U == 1U) ? 3U : 4U);
    }
    noisy[40] = 0U;
    noisy[41] = 3U;
    noisy[42] = 0U;
    noisy[43] = 4U;
    noisy[44] = 0U;
    noisy[45] = 3U;
    noisy[46] = 0U;
    noisy[47] = 1U; /* triggers STARVED */
    for (size_t i = 48U; i < 60U; ++i) {
        noisy[i] = 2U;
    }

    uint32_t shrunk[60];
    size_t shrunk_len = 0U;
    causim_shrink_stats_t stats;
    TEST_CHECK(causim_shrink_action_script(
                   noisy, 60U, replay_demo_script_fails, NULL, 0U,
                   shrunk, &shrunk_len, &stats) == CAUSIM_OK);
    TEST_CHECK(shrunk_len == 5U);
    TEST_CHECK(shrunk[0] == 0U && shrunk[1] == 0U && shrunk[2] == 0U &&
               shrunk[3] == 0U && shrunk[4] == 1U);
    TEST_CHECK(stats.initial_len == 60U && stats.final_len == 5U && stats.trials > 0U);

    /* 3. Mask64 shrinker minimizes 24 noisy fault bits -> exact 2 bits (7 & 19) */
    uint64_t noisy_mask = 0x00FFFFFFULL;
    uint64_t shrunk_mask = 0ULL;
    causim_shrink_stats_t mstats;
    TEST_CHECK(causim_shrink_mask64(noisy_mask, mask64_two_bit_bug, NULL, 0U,
                                    &shrunk_mask, &mstats) == CAUSIM_OK);
    TEST_CHECK(shrunk_mask == ((1ULL << 7) | (1ULL << 19)));
    TEST_CHECK(mstats.initial_len == 24U && mstats.final_len == 2U);
}

static void test_declarative_config_profile(void) {
    causim_sim_t *sim = make_external_sim(9ULL);
    causim_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);

    const char *json =
        "{\n"
        "  \"schema\": \"causim.profile.v1\",\n"
        "  \"description\": \"override weights, steps, and gate\",\n"
        "  \"extra_nested\": {\"arr\": [1, true, null, \"x\\ny\"], \"neg\": -3.5e2},\n"
        "  \"steps\": 12,\n"
        "  \"actions\": {\n"
        "    \"emit_low\": {\"weight\": 0, \"cooldown_steps\": 3, \"is_fault\": true},\n"
        "    \"emit_crit\": 7,\n"
        "    \"nonexistent_action\": 99\n"
        "  },\n"
        "  \"fault_gates\": {\n"
        "    \"consumer_stall\": {\"mode\": \"MASK64\", \"mask64\": \"0x24\", \"max_hits\": 5, \"cooldown_calls\": 1},\n"
        "    \"missing_gate\": {\"mode\": \"OFF\"}\n"
        "  }\n"
        "}\n";

    TEST_CHECK(causim_scenario_apply_config_json(&sc, json) == CAUSIM_OK);
    TEST_CHECK(causim_scenario_effective_steps(&sc, 999ULL) == 12ULL);
    TEST_CHECK(sc.actions[0].weight == 0U);
    TEST_CHECK(sc.actions[0].cooldown_steps == 3U);
    TEST_CHECK(sc.actions[0].is_fault == true);
    TEST_CHECK(sc.actions[1].weight == 7U);
    TEST_CHECK(st.stall_gate.mode == CAUSIM_FAULT_MASK64);
    TEST_CHECK(st.stall_gate.mask64 == 0x24ULL);
    TEST_CHECK(st.stall_gate.max_hits == 5ULL);
    TEST_CHECK(st.stall_gate.cooldown_calls == 1ULL);

    /* Verify fault gate actually fires on bits 2 and 5 */
    bool hits[8];
    for (int i = 0; i < 8; ++i) {
        hits[i] = causim_fault_gate_should_fire(&st.stall_gate, sim);
    }
    TEST_CHECK(!hits[0] && !hits[1] && hits[2] && !hits[3] && !hits[4] && hits[5]);
    TEST_CHECK(st.stall_gate.fired_mask64 == 0x24ULL);

    /* Verify causim_scenario_run honors config_steps_override (12 instead of 200)
     * and never picks emit_low (weight == 0). */
    TEST_CHECK(causim_scenario_run(&sc, 200ULL) == CAUSIM_OK);
    TEST_CHECK(sc.total_steps_executed == 12ULL);
    TEST_CHECK(sc.actions[0].exec_count == 0ULL);

    /* Verify file loader & malformed JSON rejection */
    const char *tmp_cfg = "/tmp/causim_test_profile.json";
    FILE *fp = fopen(tmp_cfg, "w");
    TEST_CHECK(fp != NULL);
    fputs("{\"steps\": 5, \"fault_gates\": {\"consumer_stall\": {\"mode\": \"PROB_PPM\", \"prob_ppm\": 250000}}}", fp);
    fclose(fp);
    TEST_CHECK(causim_scenario_apply_config_file(&sc, tmp_cfg) == CAUSIM_OK);
    TEST_CHECK(causim_scenario_effective_steps(&sc, 100ULL) == 5ULL);
    TEST_CHECK(st.stall_gate.mode == CAUSIM_FAULT_PROB_PPM);
    TEST_CHECK(st.stall_gate.prob_ppm == 250000U);
    remove(tmp_cfg);

    TEST_CHECK(causim_scenario_apply_config_json(&sc, "{broken") == CAUSIM_ERR_INVALID_ARG);
    TEST_CHECK(causim_scenario_apply_config_json(&sc, "{\"steps\": 1} trailing") == CAUSIM_ERR_INVALID_ARG);
    TEST_CHECK(causim_scenario_apply_config_json(&sc, "{\"fault_gates\":{\"consumer_stall\":{\"mode\":\"BAD\"}}}") == CAUSIM_ERR_INVALID_ARG);
    TEST_CHECK(causim_scenario_apply_config_file(&sc, "/tmp/causim_does_not_exist_999.json") == CAUSIM_ERR_IO);

    causim_sim_destroy(sim);
}

static void test_coverage_and_state_feedback(void) {
    causim_sim_t *sim = make_external_sim(11ULL);
    causim_cov_stats_t s0 = causim_cov_get_stats();
    uint32_t base_edges = s0.edges_hit;

    causim_cov_record_edge(101U);
    causim_cov_record_edge(202U);
    causim_cov_record_edge(101U); /* duplicate */

    uint64_t h1 = causim_cov_mix_u64(0ULL, 1ULL);
    uint64_t h2 = causim_cov_mix_u64(h1, 42ULL);
    causim_cov_record_state(h1);
    causim_cov_record_state(h2);
    causim_cov_record_state(h1); /* duplicate */
    causim_cov_record_state_tag("fsm", 3ULL);

    causim_cov_stats_t s1 = causim_cov_get_stats();
    TEST_CHECK(s1.edges_hit >= base_edges + 2U);
    TEST_CHECK(s1.states_hit == 3U);
    TEST_CHECK(s1.total_state_hits == 4ULL);

    uint64_t states[8];
    size_t nst = causim_cov_copy_state_hashes(states, 8U);
    TEST_CHECK(nst == 3U && states[0] == h1 && states[1] == h2);

    const char *cov_rep = "/tmp/causim_cov_test_report.json";
    TEST_CHECK(causim_report_export_json(sim, NULL, cov_rep) == CAUSIM_OK);
    FILE *fp = fopen(cov_rep, "r");
    TEST_CHECK(fp != NULL);
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1U, fp);
    buf[n] = '\0';
    fclose(fp);
    remove(cov_rep);

    TEST_CHECK(strstr(buf, "\"coverage\"") != NULL);
    TEST_CHECK(strstr(buf, "\"states_hit\": 3") != NULL);
    TEST_CHECK(strstr(buf, "\"edge_ids\"") != NULL);
    TEST_CHECK(strstr(buf, "\"state_hashes\"") != NULL);

    causim_sim_destroy(sim);
}

static int run_cli_mode(int argc, char **argv) {
    uint64_t seed = 777ULL;
    const char *script_csv = NULL;
    const char *report_path = NULL;
    const char *trace_path = NULL;
    const char *config_path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) {
            script_csv = argv[++i];
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            report_path = argv[++i];
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        } else if ((strcmp(argv[i], "--causim-config") == 0 || strcmp(argv[i], "--profile") == 0) &&
                   i + 1 < argc) {
            config_path = argv[++i];
        }
    }

    causim_sim_t *sim = make_external_sim(seed);
    causim_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);
    if (config_path && causim_scenario_apply_config_file(&sc, config_path) != CAUSIM_OK) {
        causim_sim_destroy(sim);
        return 2;
    }

    if (script_csv) {
        uint32_t ids[CAUSIM_SCENARIO_MAX_HISTORY];
        size_t count = 0U;
        if (causim_script_parse_csv(script_csv, ids, CAUSIM_SCENARIO_MAX_HISTORY, &count) != CAUSIM_OK) {
            causim_sim_destroy(sim);
            return 2;
        }
        (void)causim_scenario_run_script(&sc, ids, count);
    } else {
        (void)causim_scenario_run(&sc, 200ULL);
    }

    if (report_path) {
        (void)causim_report_export_json(sim, &sc, report_path);
    }
    if (trace_path) {
        (void)causim_trace_export_perfetto(causim_sim_trace(sim), trace_path);
    }
    causim_run_result_t res = causim_sim_result(sim);
    causim_sim_destroy(sim);
    if (res.status != CAUSIM_OK) {
        fprintf(stderr, "FAIL seed=%llu reason=%s\n", (unsigned long long)seed, res.reason);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        return run_cli_mode(argc, argv);
    }
    test_fault_gates();
    test_pair_tracker();
    test_ring_oracle();
    test_pool_oracle();
    test_poison_and_canary();
    test_liveness_oracle();
    test_scenario_and_json_report();
    test_shrinkers_and_csv_parser();
    test_declarative_config_profile();
    test_coverage_and_state_feedback();
    printf("[test_bricks_scenario] ALL PASSED\n");
    return 0;
}
