#include "detbus/detbus.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

static detbus_sim_t *make_external_sim(uint64_t seed) {
    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 0U;
    cfg.livelock_step_limit = 0U;
    detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
    TEST_CHECK(sim != NULL);
    return sim;
}

static void test_fault_gates(void) {
    detbus_sim_t *sim1 = make_external_sim(42ULL);
    detbus_sim_t *sim2 = make_external_sim(42ULL);

    /* OFF mode */
    detbus_fault_gate_t g_off;
    detbus_fault_gate_init_off(&g_off, "off_gate");
    for (int i = 0; i < 20; ++i) {
        TEST_CHECK(!detbus_fault_gate_should_fire(&g_off, sim1));
    }
    TEST_CHECK(g_off.calls == 20ULL && g_off.hits == 0ULL);

    /* ONESHOT with burst */
    detbus_fault_gate_t g_one;
    detbus_fault_gate_init_oneshot(&g_one, "oneshot_eagain", 3ULL, 2ULL);
    bool expected_one[7] = {false, false, false, true, true, false, false};
    for (int i = 0; i < 7; ++i) {
        TEST_CHECK(detbus_fault_gate_should_fire(&g_one, sim1) == expected_one[i]);
    }
    TEST_CHECK(g_one.hits == 2ULL);

    /* PERIODIC with max_hits */
    detbus_fault_gate_t g_per;
    detbus_fault_gate_init_periodic(&g_per, "every_3", 3ULL, 2ULL);
    bool expected_per[10] = {false, false, true, false, false, true, false, false, false, false};
    for (int i = 0; i < 10; ++i) {
        TEST_CHECK(detbus_fault_gate_should_fire(&g_per, sim1) == expected_per[i]);
    }
    TEST_CHECK(g_per.hits == 2ULL);

    /* MASK64 */
    detbus_fault_gate_t g_mask;
    detbus_fault_gate_init_mask64(&g_mask, "script_mask", (1ULL << 1) | (1ULL << 4));
    for (int i = 0; i < 8; ++i) {
        bool exp = (i == 1 || i == 4);
        TEST_CHECK(detbus_fault_gate_should_fire(&g_mask, sim1) == exp);
    }
    TEST_CHECK(g_mask.fired_mask64 == ((1ULL << 1) | (1ULL << 4)));

    /* PROB_PPM determinism + cooldown + max_hits */
    detbus_fault_gate_t gp1, gp2;
    detbus_fault_gate_init_prob(&gp1, "prob_drop", 500000U, 5ULL, 2ULL);
    detbus_fault_gate_init_prob(&gp2, "prob_drop", 500000U, 5ULL, 2ULL);
    for (int i = 0; i < 64; ++i) {
        bool r1 = detbus_fault_gate_should_fire(&gp1, sim1);
        bool r2 = detbus_fault_gate_should_fire(&gp2, sim2);
        TEST_CHECK(r1 == r2);
    }
    TEST_CHECK(gp1.hits <= 5ULL);
    TEST_CHECK(gp1.hits == gp2.hits);

    detbus_sim_destroy(sim1);
    detbus_sim_destroy(sim2);
}

static void test_pair_tracker(void) {
    /* 1. Clean reconciliation + late reply allowed after cancel */
    detbus_sim_t *sim = make_external_sim(100ULL);
    detbus_pair_tracker_t tr;
    detbus_pair_tracker_init(&tr, "ipc_req", 16U, true);
    TEST_CHECK(detbus_pair_tracker_attach(&tr, sim) == DETBUS_OK);

    const char *msg1 = "hello_query";
    uint64_t h1 = detbus_fnv1a64(msg1, strlen(msg1));
    TEST_CHECK(detbus_pair_send(&tr, sim, 1ULL, 0U, 0x10U, h1, 5000ULL));
    TEST_CHECK(detbus_sim_step_to_ns(sim, 2000ULL) == DETBUS_OK);
    TEST_CHECK(detbus_pair_recv(&tr, sim, 1ULL, 0U, 0x10U, h1));

    /* Cancel an in-flight request and accept its late reply cleanly */
    TEST_CHECK(detbus_pair_send(&tr, sim, 2ULL, 1U, 0x20U, h1, 1000ULL));
    TEST_CHECK(detbus_pair_cancel(&tr, sim, 2ULL));
    TEST_CHECK(detbus_pair_recv(&tr, sim, 2ULL, 1U, 0x20U, h1));
    TEST_CHECK(tr.total_late_replies == 1ULL);
    TEST_CHECK(detbus_pair_assert_drained(&tr, sim));
    TEST_CHECK(!detbus_sim_is_failed(sim));
    detbus_sim_destroy(sim);

    /* 2. Cross-talk detection */
    sim = make_external_sim(101ULL);
    detbus_pair_tracker_init(&tr, "ipc_req", 16U, false);
    TEST_CHECK(detbus_pair_send(&tr, sim, 10ULL, 1U, 0xAAU, 0x1234ULL, 0ULL));
    TEST_CHECK(!detbus_pair_recv(&tr, sim, 10ULL, 2U, 0xAAU, 0x1234ULL));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "cross-talk") != NULL);
    detbus_sim_destroy(sim);

    /* 3. Payload corruption detection */
    sim = make_external_sim(102ULL);
    detbus_pair_tracker_init(&tr, "ipc_req", 16U, false);
    TEST_CHECK(detbus_pair_send(&tr, sim, 11ULL, 0U, 1U, 0xCAFEULL, 0ULL));
    TEST_CHECK(!detbus_pair_recv(&tr, sim, 11ULL, 0U, 1U, 0xBAD0ULL));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "corruption") != NULL);
    detbus_sim_destroy(sim);

    /* 4. Timeout invariant catches hung request */
    sim = make_external_sim(103ULL);
    detbus_pair_tracker_init(&tr, "ipc_req", 16U, false);
    TEST_CHECK(detbus_pair_tracker_attach(&tr, sim) == DETBUS_OK);
    TEST_CHECK(detbus_pair_send(&tr, sim, 12ULL, 0U, 1U, 0x1ULL, 500ULL));
    TEST_CHECK(detbus_sim_step_to_ns(sim, 600ULL) != DETBUS_OK);
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "timeout") != NULL);
    detbus_sim_destroy(sim);
}

static void test_ring_oracle(void) {
    /* 1. Strict ring wrap-around 4x */
    detbus_sim_t *sim = make_external_sim(200ULL);
    detbus_ring_oracle_t ro;
    detbus_ring_oracle_init(&ro, "sq_ring", 8U, false);

    for (uint64_t seq = 1ULL; seq <= 32ULL; ++seq) {
        TEST_CHECK(detbus_ring_oracle_push(&ro, sim, seq, seq * 31ULL));
        if ((seq % 4ULL) == 0ULL) {
            for (uint64_t k = seq - 3ULL; k <= seq; ++k) {
                TEST_CHECK(detbus_ring_oracle_pop(&ro, sim, k, k * 31ULL));
            }
        }
    }
    TEST_CHECK(detbus_ring_oracle_wraps(&ro) == 4ULL);
    TEST_CHECK(detbus_ring_oracle_assert_drained(&ro, sim));
    TEST_CHECK(!detbus_sim_is_failed(sim));
    detbus_sim_destroy(sim);

    /* 2. Overwrite log-ring accounts for overwritten oldest items */
    sim = make_external_sim(201ULL);
    detbus_ring_oracle_init(&ro, "log_ring", 4U, true);
    for (uint64_t seq = 1ULL; seq <= 10ULL; ++seq) {
        TEST_CHECK(detbus_ring_oracle_push(&ro, sim, seq, seq));
    }
    TEST_CHECK(ro.total_overwritten == 6ULL);
    for (uint64_t seq = 7ULL; seq <= 10ULL; ++seq) {
        TEST_CHECK(detbus_ring_oracle_pop(&ro, sim, seq, seq));
    }
    TEST_CHECK(detbus_ring_oracle_assert_drained(&ro, sim));
    TEST_CHECK(!detbus_sim_is_failed(sim));
    detbus_sim_destroy(sim);

    /* 3. Strict mode catches silent out-of-order pop */
    sim = make_external_sim(202ULL);
    detbus_ring_oracle_init(&ro, "sq_ring", 4U, false);
    TEST_CHECK(detbus_ring_oracle_push(&ro, sim, 1ULL, 100ULL));
    TEST_CHECK(detbus_ring_oracle_push(&ro, sim, 2ULL, 200ULL));
    TEST_CHECK(!detbus_ring_oracle_pop(&ro, sim, 2ULL, 200ULL));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "FIFO order mismatch") != NULL);
    detbus_sim_destroy(sim);
}

static void test_pool_oracle(void) {
    /* 1. Critical starvation caught when low-prio traffic fills shared pool */
    detbus_sim_t *sim = make_external_sim(300ULL);
    detbus_pool_oracle_t po;
    detbus_pool_oracle_init(&po, "event_pool", 4U, 1U);
    TEST_CHECK(detbus_pool_oracle_attach(&po, sim) == DETBUS_OK);

    for (uint64_t id = 1ULL; id <= 4ULL; ++id) {
        TEST_CHECK(detbus_pool_oracle_on_alloc(&po, sim, id, DETBUS_POOL_LOW, true));
    }
    /* Low-prio drop is expected when full */
    TEST_CHECK(detbus_pool_oracle_on_alloc(&po, sim, 5ULL, DETBUS_POOL_LOW, false));
    TEST_CHECK(!detbus_sim_is_failed(sim));
    /* Critical drop while crit_active == 0 < reserve == 1 MUST fail */
    TEST_CHECK(!detbus_pool_oracle_on_alloc(&po, sim, 99ULL, DETBUS_POOL_CRITICAL, false));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "STARVED") != NULL);
    detbus_sim_destroy(sim);

    /* 2. Double-free detection */
    sim = make_external_sim(301ULL);
    detbus_pool_oracle_init(&po, "buf_pool", 4U, 0U);
    TEST_CHECK(detbus_pool_oracle_on_alloc(&po, sim, 7ULL, DETBUS_POOL_NORMAL, true));
    TEST_CHECK(detbus_pool_oracle_on_free(&po, sim, 7ULL));
    TEST_CHECK(!detbus_pool_oracle_on_free(&po, sim, 7ULL));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "double-free") != NULL);
    detbus_sim_destroy(sim);

    /* 3. Leak at drain */
    sim = make_external_sim(302ULL);
    detbus_pool_oracle_init(&po, "buf_pool", 4U, 0U);
    TEST_CHECK(detbus_pool_oracle_on_alloc(&po, sim, 1ULL, DETBUS_POOL_NORMAL, true));
    TEST_CHECK(!detbus_pool_oracle_assert_drained(&po, sim));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "leak") != NULL);
    detbus_sim_destroy(sim);
}

static void test_poison_and_canary(void) {
    /* 1. Poison leak caught */
    detbus_sim_t *sim = make_external_sim(400ULL);
    uint8_t buf[32];
    detbus_poison_fill_u32(buf, sizeof(buf), 0xDEADBEEFU);
    /* Overwrite only first 16 bytes, leaving stale poison in tail */
    memset(buf, 0x11, 16U);
    TEST_CHECK(!detbus_poison_check_no_u32(sim, "xid_body", buf, sizeof(buf), 0xDEADBEEFU));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "0xdeadbeef") != NULL);
    detbus_sim_destroy(sim);

    /* 2. Clean overwrite passes */
    sim = make_external_sim(401ULL);
    memset(buf, 0x00, sizeof(buf));
    TEST_CHECK(detbus_poison_check_no_u32(sim, "xid_body", buf, sizeof(buf), 0xDEADBEEFU));
    TEST_CHECK(!detbus_sim_is_failed(sim));
    detbus_sim_destroy(sim);

    /* 3. Canary guard catches 1-byte trailing OOB write */
    sim = make_external_sim(402ULL);
    uint8_t arena[16 + 64 + 16];
    detbus_canary_guard_t cg;
    detbus_canary_init(&cg, "bulk_buf", arena, 16U, 64U, 0xA5U);
    uint8_t *payload = (uint8_t *)detbus_canary_payload(&cg);
    memset(payload, 0x5AU, 64U);
    TEST_CHECK(detbus_canary_verify(&cg, sim));
    /* Corrupt 1 byte past end */
    payload[64] = 0x00U;
    TEST_CHECK(!detbus_canary_verify(&cg, sim));
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "trailing guard corrupted") != NULL);
    detbus_sim_destroy(sim);
}

static void test_liveness_oracle(void) {
    /* 1. Healthy isolation: ch0 stalled intentionally, ch1 keeps beating -> PASS */
    detbus_sim_t *sim = make_external_sim(500ULL);
    detbus_liveness_oracle_t lo;
    detbus_liveness_init(&lo, "vf_isolation");
    int vf0 = detbus_liveness_register(&lo, sim, "vf0", 1000ULL);
    int vf1 = detbus_liveness_register(&lo, sim, "vf1", 1000ULL);
    TEST_CHECK(vf0 >= 0 && vf1 >= 0);
    TEST_CHECK(detbus_liveness_attach(&lo, sim) == DETBUS_OK);

    detbus_liveness_set_stalled(&lo, sim, vf0, true);
    for (uint64_t t = 500ULL; t <= 3000ULL; t += 500ULL) {
        TEST_CHECK(detbus_sim_step_to_ns(sim, t) == DETBUS_OK);
        detbus_liveness_beat(&lo, sim, vf1, 1ULL);
    }
    TEST_CHECK(!detbus_sim_is_failed(sim));
    detbus_sim_destroy(sim);

    /* 2. Head-of-line blocking: ch0 stalled freezes ch1 -> FAIL */
    sim = make_external_sim(501ULL);
    detbus_liveness_init(&lo, "vf_isolation");
    vf0 = detbus_liveness_register(&lo, sim, "vf0", 1000ULL);
    vf1 = detbus_liveness_register(&lo, sim, "vf1", 1000ULL);
    TEST_CHECK(detbus_liveness_attach(&lo, sim) == DETBUS_OK);

    detbus_liveness_set_stalled(&lo, sim, vf0, true);
    TEST_CHECK(detbus_sim_step_to_ns(sim, 1500ULL) != DETBUS_OK);
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(strstr(detbus_sim_result(sim).reason, "'vf1' starved") != NULL);
    detbus_sim_destroy(sim);
}

/* ---- Scenario Engine + Script Replay + Structured JSON Report test ---- */

typedef struct demo_sc_state {
    detbus_pool_oracle_t  pool;
    detbus_fault_gate_t   stall_gate;
    uint64_t              next_id;
    uint64_t              now_ns;
    bool                  consumer_stalled;
    uint64_t              active_ids[8];
    size_t                active_count;
} demo_sc_state_t;

static bool can_stall(detbus_sim_t *sim, void *ctx) {
    (void)sim;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    return !st->consumer_stalled;
}

static bool can_resume(detbus_sim_t *sim, void *ctx) {
    (void)sim;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    return st->consumer_stalled;
}

static void act_emit_low(detbus_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    uint64_t id = ++st->next_id;
    bool ok = (st->active_count < 4U);
    if (ok) {
        st->active_ids[st->active_count++] = id;
    }
    (void)detbus_pool_oracle_on_alloc(&st->pool, sim, id, DETBUS_POOL_LOW, ok);
}

static void act_emit_crit(detbus_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    uint64_t id = ++st->next_id;
    /* Deliberate shared-pool bug: critical shares the same 4 slots with low! */
    bool ok = (st->active_count < 4U);
    if (ok) {
        st->active_ids[st->active_count++] = id;
    }
    (void)detbus_pool_oracle_on_alloc(&st->pool, sim, id, DETBUS_POOL_CRITICAL, ok);
}

static void act_drain_one(detbus_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    if (st->consumer_stalled || st->active_count == 0U) {
        return;
    }
    uint64_t id = st->active_ids[--st->active_count];
    (void)detbus_pool_oracle_on_free(&st->pool, sim, id);
}

static void act_stall(detbus_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    if (detbus_fault_gate_should_fire(&st->stall_gate, sim)) {
        st->consumer_stalled = true;
    }
}

static void act_resume(detbus_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)sim;
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    st->consumer_stalled = false;
}

static void on_sc_step(detbus_sim_t *sim, uint64_t step_idx, void *ctx) {
    (void)step_idx;
    demo_sc_state_t *st = (demo_sc_state_t *)ctx;
    st->now_ns += 100ULL;
    (void)detbus_sim_step_to_ns(sim, st->now_ns);
}

static void setup_demo_scenario(detbus_sim_t *sim, detbus_scenario_t *sc, demo_sc_state_t *st) {
    memset(st, 0, sizeof(*st));
    detbus_pool_oracle_init(&st->pool, "shared_xid_pool", 4U, 1U);
    detbus_fault_gate_init_prob(&st->stall_gate, "consumer_stall", 1000000U, 0ULL, 0ULL);

    detbus_scenario_init(sc, sim, "shared_pool_chaos");
    TEST_CHECK(detbus_scenario_attach_gate(sc, &st->stall_gate) == DETBUS_OK);
    detbus_scenario_set_step_hook(sc, on_sc_step, st);

    detbus_scenario_action_cfg_t a0 = {"emit_low", 50U, 0U, false, NULL, act_emit_low, st};
    detbus_scenario_action_cfg_t a1 = {"emit_crit", 20U, 0U, false, NULL, act_emit_crit, st};
    detbus_scenario_action_cfg_t a2 = {"drain_one", 35U, 0U, false, NULL, act_drain_one, st};
    detbus_scenario_action_cfg_t a3 = {"stall_consumer", 15U, 3U, true, can_stall, act_stall, st};
    detbus_scenario_action_cfg_t a4 = {"resume_consumer", 10U, 2U, false, can_resume, act_resume, st};

    TEST_CHECK(detbus_scenario_add_action(sc, &a0) == 0);
    TEST_CHECK(detbus_scenario_add_action(sc, &a1) == 1);
    TEST_CHECK(detbus_scenario_add_action(sc, &a2) == 2);
    TEST_CHECK(detbus_scenario_add_action(sc, &a3) == 3);
    TEST_CHECK(detbus_scenario_add_action(sc, &a4) == 4);
}

static void test_scenario_and_json_report(void) {
    /* 1. Randomized run catches shared-pool critical starvation */
    detbus_sim_t *sim = make_external_sim(777ULL);
    detbus_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);

    detbus_status_t rc = detbus_scenario_run(&sc, 200ULL);
    TEST_CHECK(rc == DETBUS_ERR_INVARIANT);
    TEST_CHECK(detbus_sim_is_failed(sim));
    TEST_CHECK(sc.history_count > 0U);

    /* Export structured JSON failure report and verify contents */
    const char *report_path = "/tmp/detbus_test_report.json";
    TEST_CHECK(detbus_report_export_json(sim, &sc, report_path) == DETBUS_OK);

    FILE *fp = fopen(report_path, "r");
    TEST_CHECK(fp != NULL);
    char buf[8192];
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, fp);
    fclose(fp);
    buf[n] = '\0';

    TEST_CHECK(strstr(buf, "\"schema\": \"detbus.report.v1\"") != NULL);
    TEST_CHECK(strstr(buf, "\"passed\": false") != NULL);
    TEST_CHECK(strstr(buf, "\"scenario\": {") != NULL);
    TEST_CHECK(strstr(buf, "\"action_script\": [") != NULL);
    TEST_CHECK(strstr(buf, "\"fault_gates\": [") != NULL);
    TEST_CHECK(strstr(buf, "STARVED") != NULL);

    /* 2. Deterministic replay via detbus_scenario_run_script reproduces identically */
    uint32_t saved_script[DETBUS_SCENARIO_MAX_HISTORY];
    size_t saved_len = sc.history_count;
    for (size_t i = 0U; i < saved_len; ++i) {
        saved_script[i] = sc.history[i].action_id;
    }
    detbus_sim_destroy(sim);

    /* Replay exact recorded script on a fresh sim -> MUST fail at the exact same step */
    sim = make_external_sim(1ULL); /* Note: different seed! Script drives determinism! */
    setup_demo_scenario(sim, &sc, &st);
    rc = detbus_scenario_run_script(&sc, saved_script, saved_len);
    TEST_CHECK(rc == DETBUS_ERR_INVARIANT);
    TEST_CHECK(sc.total_steps_executed == saved_len);
    detbus_sim_destroy(sim);

    /* 3. Minimal shrunk script [0,0,0,0,1] reproduces the exact bug in 5 steps! */
    const uint32_t minimal_script[] = {0U, 0U, 0U, 0U, 1U};
    sim = make_external_sim(1ULL);
    setup_demo_scenario(sim, &sc, &st);
    rc = detbus_scenario_run_script(&sc, minimal_script, 5U);
    TEST_CHECK(rc == DETBUS_ERR_INVARIANT);
    TEST_CHECK(sc.total_steps_executed == 5U);
    detbus_sim_destroy(sim);
}

static bool replay_demo_script_fails(const uint32_t *script, size_t len, void *ctx) {
    (void)ctx;
    detbus_sim_t *sim = make_external_sim(1ULL);
    detbus_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);
    detbus_status_t rc = detbus_scenario_run_script(&sc, script, len);
    bool failed = (rc == DETBUS_ERR_INVARIANT) &&
                  (strstr(detbus_sim_result(sim).reason, "STARVED") != NULL);
    detbus_sim_destroy(sim);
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
    TEST_CHECK(detbus_script_parse_csv("0, 0, 2, 1", parsed, 16U, &n) == DETBUS_OK);
    TEST_CHECK(n == 4U && parsed[0] == 0U && parsed[1] == 0U && parsed[2] == 2U && parsed[3] == 1U);
    TEST_CHECK(detbus_script_parse_csv("[3,4]", parsed, 16U, &n) == DETBUS_OK);
    TEST_CHECK(n == 2U && parsed[0] == 3U && parsed[1] == 4U);
    TEST_CHECK(detbus_script_parse_csv("", parsed, 16U, &n) == DETBUS_OK && n == 0U);
    TEST_CHECK(detbus_script_parse_csv("0,abc,1", parsed, 16U, &n) == DETBUS_ERR_INVALID_ARG);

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
    detbus_shrink_stats_t stats;
    TEST_CHECK(detbus_shrink_action_script(
                   noisy, 60U, replay_demo_script_fails, NULL, 0U,
                   shrunk, &shrunk_len, &stats) == DETBUS_OK);
    TEST_CHECK(shrunk_len == 5U);
    TEST_CHECK(shrunk[0] == 0U && shrunk[1] == 0U && shrunk[2] == 0U &&
               shrunk[3] == 0U && shrunk[4] == 1U);
    TEST_CHECK(stats.initial_len == 60U && stats.final_len == 5U && stats.trials > 0U);

    /* 3. Mask64 shrinker minimizes 24 noisy fault bits -> exact 2 bits (7 & 19) */
    uint64_t noisy_mask = 0x00FFFFFFULL;
    uint64_t shrunk_mask = 0ULL;
    detbus_shrink_stats_t mstats;
    TEST_CHECK(detbus_shrink_mask64(noisy_mask, mask64_two_bit_bug, NULL, 0U,
                                    &shrunk_mask, &mstats) == DETBUS_OK);
    TEST_CHECK(shrunk_mask == ((1ULL << 7) | (1ULL << 19)));
    TEST_CHECK(mstats.initial_len == 24U && mstats.final_len == 2U);
}

static int run_cli_mode(int argc, char **argv) {
    uint64_t seed = 777ULL;
    const char *script_csv = NULL;
    const char *report_path = NULL;
    const char *trace_path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) {
            script_csv = argv[++i];
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            report_path = argv[++i];
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        }
    }

    detbus_sim_t *sim = make_external_sim(seed);
    detbus_scenario_t sc;
    demo_sc_state_t st;
    setup_demo_scenario(sim, &sc, &st);

    if (script_csv) {
        uint32_t ids[DETBUS_SCENARIO_MAX_HISTORY];
        size_t count = 0U;
        if (detbus_script_parse_csv(script_csv, ids, DETBUS_SCENARIO_MAX_HISTORY, &count) != DETBUS_OK) {
            detbus_sim_destroy(sim);
            return 2;
        }
        (void)detbus_scenario_run_script(&sc, ids, count);
    } else {
        (void)detbus_scenario_run(&sc, 200ULL);
    }

    if (report_path) {
        (void)detbus_report_export_json(sim, &sc, report_path);
    }
    if (trace_path) {
        (void)detbus_trace_export_perfetto(detbus_sim_trace(sim), trace_path);
    }
    detbus_run_result_t res = detbus_sim_result(sim);
    detbus_sim_destroy(sim);
    if (res.status != DETBUS_OK) {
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
    printf("[test_bricks_scenario] ALL PASSED\n");
    return 0;
}
