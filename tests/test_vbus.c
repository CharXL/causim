#include "causim/causim.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

#define TEST_SHM_COH  0x10000000ULL
#define TEST_SHM_NC   0x20000000ULL

typedef struct wmb_ctx {
    bool     use_wmb;
    bool     device_saw_stale;
    causim_event_t doorbell;
} wmb_ctx_t;

static void wmb_host(causim_sim_t *sim, void *arg) {
    wmb_ctx_t *c = (wmb_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    causim_vbus_shm_write32(bus, CAUSIM_AGENT_HOST, TEST_SHM_COH + 0U, 0x12345678U);
    if (c->use_wmb) {
        causim_vbus_wmb(bus, CAUSIM_AGENT_HOST);
    }
    causim_sim_signal_event(sim, &c->doorbell);
}

static void wmb_device(causim_sim_t *sim, void *arg) {
    wmb_ctx_t *c = (wmb_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    TEST_CHECK(causim_sim_wait_event(sim, &c->doorbell, 0U));
    uint32_t v = causim_vbus_shm_read32(bus, CAUSIM_AGENT_DEVICE, TEST_SHM_COH + 0U);
    if (v != 0x12345678U) {
        c->device_saw_stale = true;
    }
}

static void test_store_buffer_missing_wmb(void) {
    /* Without wmb(), store buffer holds back write so device sees stale 0! */
    bool caught = false;
    for (uint64_t seed = 1U; seed <= 30U; ++seed) {
        causim_config_t cfg = causim_config_default();
        cfg.store_drain_prob_ppm = 0U; /* keep store buffered unless wmb() is called */
        causim_sim_t *sim = causim_sim_create(seed, &cfg);
        TEST_CHECK(causim_vbus_register_shm(causim_sim_vbus(sim), "coh", TEST_SHM_COH, 4096U, true) == CAUSIM_OK);

        wmb_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.use_wmb = false;
        causim_event_init(&ctx.doorbell);

        TEST_CHECK(causim_sim_spawn(sim, "host", CAUSIM_AGENT_HOST, wmb_host, &ctx, 0U) >= 0);
        TEST_CHECK(causim_sim_spawn(sim, "dev", CAUSIM_AGENT_DEVICE, wmb_device, &ctx, 0U) >= 0);
        causim_run_result_t res = causim_sim_run(sim);
        TEST_CHECK(res.status == CAUSIM_OK);
        if (ctx.device_saw_stale) {
            caught = true;
        }
        causim_sim_destroy(sim);
    }
    TEST_CHECK(caught);

    /* With wmb(), device ALWAYS sees 0x12345678! */
    for (uint64_t seed = 1U; seed <= 30U; ++seed) {
        causim_config_t cfg = causim_config_default();
        cfg.store_drain_prob_ppm = 0U;
        causim_sim_t *sim = causim_sim_create(seed, &cfg);
        TEST_CHECK(causim_vbus_register_shm(causim_sim_vbus(sim), "coh", TEST_SHM_COH, 4096U, true) == CAUSIM_OK);

        wmb_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.use_wmb = true;
        causim_event_init(&ctx.doorbell);

        TEST_CHECK(causim_sim_spawn(sim, "host", CAUSIM_AGENT_HOST, wmb_host, &ctx, 0U) >= 0);
        TEST_CHECK(causim_sim_spawn(sim, "dev", CAUSIM_AGENT_DEVICE, wmb_device, &ctx, 0U) >= 0);
        causim_run_result_t res = causim_sim_run(sim);
        TEST_CHECK(res.status == CAUSIM_OK);
        TEST_CHECK(!ctx.device_saw_stale);
        causim_sim_destroy(sim);
    }
}

static void nc_test_fiber(causim_sim_t *sim, void *arg) {
    (void)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    /* Host reads initial 0 -> caches line 0 as valid. */
    TEST_CHECK(causim_vbus_shm_read32(bus, CAUSIM_AGENT_HOST, TEST_SHM_NC) == 0U);

    /* Device writes 0xABCD1234 and flushes to RAM. */
    causim_vbus_shm_write32(bus, CAUSIM_AGENT_DEVICE, TEST_SHM_NC, 0xABCD1234U);
    causim_vbus_dma_flush(bus, CAUSIM_AGENT_DEVICE, TEST_SHM_NC, 4U);

    /* Host reads WITHOUT dma_inv -> sees STALE cached 0! */
    TEST_CHECK(causim_vbus_shm_read32(bus, CAUSIM_AGENT_HOST, TEST_SHM_NC) == 0U);

    /* Host calls dma_inv -> now reads fresh 0xABCD1234 from RAM! */
    causim_vbus_dma_inv(bus, CAUSIM_AGENT_HOST, TEST_SHM_NC, 4U);
    TEST_CHECK(causim_vbus_shm_read32(bus, CAUSIM_AGENT_HOST, TEST_SHM_NC) == 0xABCD1234U);
}

static void test_non_coherent_cache(void) {
    causim_config_t cfg = causim_config_default();
    causim_sim_t *sim = causim_sim_create(99U, &cfg);
    TEST_CHECK(causim_vbus_register_shm(causim_sim_vbus(sim), "nc", TEST_SHM_NC, 4096U, false) == CAUSIM_OK);
    TEST_CHECK(causim_sim_spawn(sim, "nc_test", CAUSIM_AGENT_HOST, nc_test_fiber, NULL, 0U) >= 0);

    causim_run_result_t res = causim_sim_run(sim);
    TEST_CHECK(res.status == CAUSIM_OK);
    causim_sim_destroy(sim);
}

static void false_sharing_fiber(causim_sim_t *sim, void *arg) {
    (void)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    /* Host writes offset 0 and Device writes offset 16 inside the SAME 64B cache line! */
    causim_vbus_shm_write32(bus, CAUSIM_AGENT_HOST, TEST_SHM_NC + 0U, 0x1111U);
    causim_vbus_wmb(bus, CAUSIM_AGENT_HOST);
    causim_vbus_shm_write32(bus, CAUSIM_AGENT_DEVICE, TEST_SHM_NC + 16U, 0x2222U);
    causim_vbus_wmb(bus, CAUSIM_AGENT_DEVICE);
}

static void test_false_sharing_detection(void) {
    causim_config_t cfg = causim_config_default();
    cfg.detect_false_sharing = true;
    causim_sim_t *sim = causim_sim_create(123U, &cfg);
    TEST_CHECK(causim_vbus_register_shm(causim_sim_vbus(sim), "nc", TEST_SHM_NC, 4096U, false) == CAUSIM_OK);
    TEST_CHECK(causim_sim_spawn(sim, "fs", CAUSIM_AGENT_HOST, false_sharing_fiber, NULL, 0U) >= 0);

    causim_run_result_t res = causim_sim_run(sim);
    TEST_CHECK(res.status == CAUSIM_ERR_CACHE_CONFLICT);
    causim_sim_destroy(sim);
}

int main(void) {
    test_store_buffer_missing_wmb();
    test_non_coherent_cache();
    test_false_sharing_detection();
    printf("[test_vbus] ALL PASSED\n");
    return 0;
}
