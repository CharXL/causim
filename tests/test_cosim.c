/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Tests for External-Clock Driven Mode (native_sim / QEMU) and Lockstep Co-Sim RPC.
 */

#define _POSIX_C_SOURCE 200809L

#include "detbus_cosim.h"
#include "test_common.h"

#define CHECK(c)      TEST_CHECK(c)
#define CHECK_EQ(a,b) TEST_CHECK((a) == (b))

#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---------- Test 1: External-clock driven mode + chained timers + external IRQ sink ---------- */

typedef struct ext_irq_log {
    uint32_t vectors[32];
    uint64_t times_ns[32];
    size_t   count;
} ext_irq_log_t;

static void test_ext_irq_sink(detbus_sim_t *sim, uint32_t vector, void *ctx) {
    ext_irq_log_t *log = (ext_irq_log_t *)ctx;
    if (log->count < 32U) {
        log->vectors[log->count] = vector;
        log->times_ns[log->count] = detbus_sim_now_ns(sim);
        log->count++;
    }
}

typedef struct chain_ctx {
    uint32_t fires;
    uint64_t fire_times[4];
} chain_ctx_t;

static void chained_timer_cb(detbus_sim_t *sim, void *arg) {
    chain_ctx_t *c = (chain_ctx_t *)arg;
    if (c->fires < 4U) {
        c->fire_times[c->fires] = detbus_sim_now_ns(sim);
    }
    c->fires++;
    if (c->fires == 1U) {
        /* Schedule a follow-up timer inside the same step window. */
        (void)detbus_sim_schedule_timer(sim, 150U, chained_timer_cb, c);
    }
}

static void test_external_clock_and_virq_sink(void) {
    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 0U;
    cfg.livelock_step_limit = 0U;
    detbus_sim_t *sim = detbus_sim_create(42U, &cfg);
    CHECK(sim != NULL);
    CHECK_EQ(detbus_sim_next_event_ns(sim), UINT64_MAX);

    ext_irq_log_t ilog = {0};
    detbus_virq_t *virq = detbus_sim_virq(sim);
    detbus_virq_set_external_sink(virq, test_ext_irq_sink, &ilog);

    detbus_irq_fault_cfg_t fcfg = detbus_irq_fault_default();
    fcfg.delay_min_ns = 100U;
    fcfg.delay_max_ns = 100U;
    fcfg.drop_prob_ppm = 0U;
    fcfg.storm_prob_ppm = 1000000U; /* Always inject burst */
    fcfg.storm_max_burst = 2U;
    fcfg.storm_gap_ns = 50U;
    detbus_virq_set_fault_cfg(virq, &fcfg);

    chain_ctx_t cctx = {0};
    CHECK_EQ(detbus_sim_schedule_timer(sim, 200U, chained_timer_cb, &cctx), DETBUS_OK);
    CHECK_EQ(detbus_sim_next_event_ns(sim), 200U);

    detbus_virq_raise(virq, 9U);
    CHECK_EQ(detbus_sim_next_event_ns(sim), 100U);

    /* Step to 500ns: should fire IRQ@100, storm IRQ(s)@150/200, timer1@200, timer2@350! */
    CHECK_EQ(detbus_sim_step_to_ns(sim, 500U), DETBUS_OK);
    CHECK_EQ(detbus_sim_now_ns(sim), 500U);
    CHECK_EQ(cctx.fires, 2U);
    CHECK_EQ(cctx.fire_times[0], 200U);
    CHECK_EQ(cctx.fire_times[1], 350U);
    CHECK(ilog.count >= 2U);
    CHECK_EQ(ilog.vectors[0], 9U);
    CHECK_EQ(ilog.times_ns[0], 100U);

    /* Verify masking queues pending IRQ until unmasked. */
    size_t before_mask = ilog.count;
    detbus_virq_mask(virq, 12U, true);
    fcfg.storm_prob_ppm = 0U;
    detbus_virq_set_fault_cfg(virq, &fcfg);
    detbus_virq_raise(virq, 12U);
    CHECK_EQ(detbus_sim_step_to_ns(sim, 800U), DETBUS_OK);
    CHECK_EQ(ilog.count, before_mask);

    detbus_virq_mask(virq, 12U, false);
    CHECK_EQ(ilog.count, before_mask + 1U);
    CHECK_EQ(ilog.vectors[before_mask], 12U);

    detbus_sim_destroy(sim);
}

/* ---------- Test 2: Two-process Lockstep Co-Sim RPC (Clean vs Missing WMB + Determinism) ---------- */

#define COSIM_MMIO_BASE 0x50000000ULL
#define COSIM_SHM_BASE  0x90000000ULL
#define COSIM_IRQ_VEC   5U

typedef struct srv_state {
    uint32_t last_val;
    uint32_t mmio_writes;
} srv_state_t;

static uint32_t srv_mmio_rd(detbus_sim_t *sim, uint64_t offset, void *ctx) {
    (void)sim;
    srv_state_t *st = (srv_state_t *)ctx;
    return (offset == 0U) ? st->last_val : st->mmio_writes;
}

static void srv_mmio_wr(detbus_sim_t *sim, uint64_t offset, uint32_t val, void *ctx) {
    srv_state_t *st = (srv_state_t *)ctx;
    if (offset == 0U) {
        detbus_vbus_t *bus = detbus_sim_vbus(sim);
        uint32_t shm_val = 0U;
        detbus_vbus_dma_inv(bus, DETBUS_AGENT_HOST, COSIM_SHM_BASE, sizeof(shm_val));
        detbus_vbus_shm_read(bus, DETBUS_AGENT_HOST, COSIM_SHM_BASE, &shm_val, sizeof(shm_val));
        if (shm_val != val) {
            detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                            "Co-Sim weak-memory violation: doorbell=%u shm=%u", val, shm_val);
            return;
        }
        st->last_val = shm_val;
        st->mmio_writes++;
        detbus_virq_raise(detbus_sim_virq(sim), COSIM_IRQ_VEC);
    }
}

typedef struct cli_irq_counter {
    uint32_t count;
    uint64_t last_time;
} cli_irq_counter_t;

static void cli_irq_cb(uint32_t vec, uint64_t sim_time_ns, void *ctx) {
    cli_irq_counter_t *c = (cli_irq_counter_t *)ctx;
    if (vec == COSIM_IRQ_VEC) {
        c->count++;
        c->last_time = sim_time_ns;
    }
}

static detbus_run_result_t run_cosim_pair(uint64_t seed, bool issue_wmb_and_flush,
                                          uint64_t *out_final_now_ns) {
    int fds[2];
    CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        detbus_cosim_client_t cli;
        if (detbus_cosim_client_init(&cli, fds[1], true) != DETBUS_OK) {
            _exit(2);
        }
        cli_irq_counter_t ic = {0};
        detbus_cosim_client_set_irq_cb(&cli, cli_irq_cb, &ic);

        uint64_t got_seed = 0U;
        if (detbus_cosim_client_hello(&cli, &got_seed) != DETBUS_OK || got_seed != seed) {
            _exit(3);
        }

        uint64_t t = 0U;
        for (uint32_t k = 1U; k <= 8U; ++k) {
            uint32_t payload = 0xAA00U + k;
            if (detbus_cosim_client_shm_write(&cli, DETBUS_AGENT_DEVICE,
                                              COSIM_SHM_BASE, &payload, sizeof(payload)) != DETBUS_OK) {
                break;
            }
            if (issue_wmb_and_flush) {
                if (detbus_cosim_client_barrier(&cli, DETBUS_AGENT_DEVICE,
                                                DETBUS_COSIM_BARRIER_WMB) != DETBUS_OK) {
                    break;
                }
                if (detbus_cosim_client_dma_flush(&cli, DETBUS_AGENT_DEVICE,
                                                  COSIM_SHM_BASE, sizeof(payload)) != DETBUS_OK) {
                    break;
                }
            }
            if (detbus_cosim_client_mmio_write(&cli, DETBUS_AGENT_DEVICE,
                                               COSIM_MMIO_BASE, 4U, payload) != DETBUS_OK) {
                break;
            }
            t += 300U;
            if (detbus_cosim_client_step(&cli, t, NULL) != DETBUS_OK) {
                break;
            }
            uint64_t rd_val = 0U;
            if (detbus_cosim_client_mmio_read(&cli, DETBUS_AGENT_DEVICE,
                                              COSIM_MMIO_BASE, 4U, &rd_val) != DETBUS_OK ||
                rd_val != payload) {
                _exit(4);
            }
        }

        detbus_status_t final_st = DETBUS_OK;
        (void)detbus_cosim_client_shutdown(&cli, &final_st);
        detbus_cosim_client_close(&cli);
        if (issue_wmb_and_flush && ic.count < 8U) {
            _exit(5);
        }
        _exit(0);
    }

    close(fds[1]);
    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 0U;
    cfg.livelock_step_limit = 0U;
    cfg.enable_store_buffer = true;
    cfg.enable_cache_model = true;
    cfg.store_drain_prob_ppm = 100000U;

    detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
    CHECK(sim != NULL);

    srv_state_t st = {0};
    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    CHECK_EQ(detbus_vbus_register_mmio(bus, "MMIO", COSIM_MMIO_BASE, 0x100U,
                                       srv_mmio_rd, srv_mmio_wr, &st), DETBUS_OK);
    CHECK_EQ(detbus_vbus_register_shm(bus, "SHM", COSIM_SHM_BASE, 256U, false), DETBUS_OK);

    detbus_irq_fault_cfg_t icfg = detbus_irq_fault_default();
    icfg.delay_min_ns = 20U;
    icfg.delay_max_ns = 120U;
    icfg.drop_prob_ppm = 0U;
    icfg.storm_prob_ppm = 0U;
    detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &icfg);

    detbus_cosim_server_t srv;
    CHECK_EQ(detbus_cosim_server_init(&srv, sim, fds[0], true), DETBUS_OK);
    detbus_run_result_t res = detbus_cosim_server_run(&srv);
    detbus_cosim_server_close(&srv);

    int wstatus = 0;
    CHECK_EQ(waitpid(pid, &wstatus, 0), pid);
    if (issue_wmb_and_flush) {
        CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
        CHECK_EQ(st.mmio_writes, 8U);
    }

    if (out_final_now_ns) {
        *out_final_now_ns = res.now_ns;
    }
    detbus_sim_destroy(sim);
    return res;
}

static void test_cosim_clean_and_determinism(void) {
    uint64_t now1 = 0U, now2 = 0U;
    detbus_run_result_t r1 = run_cosim_pair(1337U, true, &now1);
    detbus_run_result_t r2 = run_cosim_pair(1337U, true, &now2);
    CHECK_EQ(r1.status, DETBUS_OK);
    CHECK_EQ(r2.status, DETBUS_OK);
    CHECK_EQ(now1, now2);
    CHECK_EQ(r1.steps, r2.steps);
}

static void test_cosim_catches_missing_wmb(void) {
    detbus_run_result_t r = run_cosim_pair(77U, false, NULL);
    CHECK_EQ(r.status, DETBUS_ERR_INVARIANT);
}

/* ---------- Test 3: Zero-Copy mmap SHM Fast Path via SCM_RIGHTS (2 MiB Bulk + Canary) ---------- */

typedef struct bulk_srv_ctx {
    detbus_cosim_shm_t    *shm;
    detbus_canary_guard_t  guard;
    bool                   verified;
} bulk_srv_ctx_t;

static void bulk_mmio_wr(detbus_sim_t *sim, uint64_t offset, uint32_t val, void *ctx) {
    (void)offset;
    bulk_srv_ctx_t *bc = (bulk_srv_ctx_t *)ctx;
    /* Verify client wrote exact 1 MiB Bulk payload into zero-copy mmap arena without clobbering canary! */
    if (!detbus_canary_verify(&bc->guard, sim)) {
        return;
    }
    const uint8_t *payload = (const uint8_t *)detbus_canary_payload(&bc->guard);
    uint64_t h = detbus_fnv1a64(payload, bc->guard.payload_bytes);
    if ((uint32_t)(h & 0xFFFFFFFFULL) != val) {
        detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                        "bulk mmap hash mismatch: expected=0x%08x got=0x%08x",
                        val, (uint32_t)(h & 0xFFFFFFFFULL));
        return;
    }
    bc->verified = true;
}

static void test_cosim_zero_copy_mmap_shm(void) {
    const size_t guard_sz = 64U;
    const size_t bulk_sz = 1024U * 1024U; /* 1 MiB (> 64 KiB socket RPC cap!) */
    const size_t total_sz = guard_sz + bulk_sz + guard_sz;

    int fds[2];
    CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        detbus_cosim_client_t cli;
        if (detbus_cosim_client_init(&cli, fds[1], true) != DETBUS_OK) {
            _exit(2);
        }
        detbus_cosim_shm_t cshm;
        if (detbus_cosim_client_map_shm(&cli, &cshm) != DETBUS_OK) {
            _exit(3);
        }
        if (cshm.base_addr != 0xC0000000ULL || cshm.size != total_sz) {
            _exit(4);
        }
        /* Write deterministic 1 MiB pattern directly into zero-copy mmap payload! */
        uint8_t *payload = (uint8_t *)cshm.ptr + guard_sz;
        for (size_t i = 0U; i < bulk_sz; ++i) {
            payload[i] = (uint8_t)((i * 131U + 17U) & 0xFFU);
        }
        uint32_t h32 = (uint32_t)(detbus_fnv1a64(payload, bulk_sz) & 0xFFFFFFFFULL);
        if (detbus_cosim_client_mmio_write(&cli, DETBUS_AGENT_DEVICE,
                                           COSIM_MMIO_BASE, 4U, h32) != DETBUS_OK) {
            _exit(5);
        }
        detbus_status_t st = DETBUS_OK;
        (void)detbus_cosim_client_shutdown(&cli, &st);
        detbus_cosim_shm_close(&cshm);
        detbus_cosim_client_close(&cli);
        _exit(st == DETBUS_OK ? 0 : 6);
    }

    close(fds[1]);
    detbus_config_t cfg = detbus_config_default();
    cfg.max_steps = 0U;
    detbus_sim_t *sim = detbus_sim_create(999ULL, &cfg);
    CHECK(sim != NULL);

    detbus_cosim_shm_t sshm;
    CHECK_EQ(detbus_cosim_shm_create(&sshm, 0xC0000000ULL, total_sz), DETBUS_OK);

    bulk_srv_ctx_t bctx;
    memset(&bctx, 0, sizeof(bctx));
    bctx.shm = &sshm;
    detbus_canary_init(&bctx.guard, "cosim_bulk_1m", sshm.ptr, guard_sz, bulk_sz, 0xA5U);

    CHECK_EQ(detbus_vbus_register_mmio(detbus_sim_vbus(sim), "BULK_DB", COSIM_MMIO_BASE,
                                       0x100U, NULL, bulk_mmio_wr, &bctx), DETBUS_OK);

    detbus_cosim_server_t srv;
    CHECK_EQ(detbus_cosim_server_init(&srv, sim, fds[0], true), DETBUS_OK);
    CHECK_EQ(detbus_cosim_server_attach_shm(&srv, &sshm), DETBUS_OK);

    detbus_run_result_t res = detbus_cosim_server_run(&srv);
    detbus_cosim_server_close(&srv);
    detbus_cosim_shm_close(&sshm);
    detbus_sim_destroy(sim);

    int wstatus = 0;
    CHECK_EQ(waitpid(pid, &wstatus, 0), pid);
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    CHECK_EQ(res.status, DETBUS_OK);
    CHECK(bctx.verified);
}

int main(void) {
    test_external_clock_and_virq_sink();
    test_cosim_clean_and_determinism();
    test_cosim_catches_missing_wmb();
    test_cosim_zero_copy_mmap_shm();
    printf("[test_cosim] ALL PASS\n");
    return 0;
}
