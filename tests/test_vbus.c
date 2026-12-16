#include "detbus/detbus.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

#define TEST_SHM_COH  0x10000000ULL
#define TEST_SHM_NC   0x20000000ULL

typedef struct wmb_ctx {
    bool     use_wmb;
    bool     device_saw_stale;
    detbus_event_t doorbell;
} wmb_ctx_t;

static void wmb_host(detbus_sim_t *sim, void *arg) {
    wmb_ctx_t *c = (wmb_ctx_t *)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);

    detbus_vbus_shm_write32(bus, DETBUS_AGENT_HOST, TEST_SHM_COH + 0U, 0x12345678U);
    if (c->use_wmb) {
        detbus_vbus_wmb(bus, DETBUS_AGENT_HOST);
    }
    detbus_sim_signal_event(sim, &c->doorbell);
}

static void wmb_device(detbus_sim_t *sim, void *arg) {
    wmb_ctx_t *c = (wmb_ctx_t *)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);

    TEST_CHECK(detbus_sim_wait_event(sim, &c->doorbell, 0U));
    uint32_t v = detbus_vbus_shm_read32(bus, DETBUS_AGENT_DEVICE, TEST_SHM_COH + 0U);
    if (v != 0x12345678U) {
        c->device_saw_stale = true;
    }
}

static void test_store_buffer_missing_wmb(void) {
    /* Without wmb(), store buffer holds back write so device sees stale 0! */
    bool caught = false;
    for (uint64_t seed = 1U; seed <= 30U; ++seed) {
        detbus_config_t cfg = detbus_config_default();
        cfg.store_drain_prob_ppm = 0U; /* keep store buffered unless wmb() is called */
        detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
        TEST_CHECK(detbus_vbus_register_shm(detbus_sim_vbus(sim), "coh", TEST_SHM_COH, 4096U, true) == DETBUS_OK);

        wmb_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.use_wmb = false;
        detbus_event_init(&ctx.doorbell);

        TEST_CHECK(detbus_sim_spawn(sim, "host", DETBUS_AGENT_HOST, wmb_host, &ctx, 0U) >= 0);
        TEST_CHECK(detbus_sim_spawn(sim, "dev", DETBUS_AGENT_DEVICE, wmb_device, &ctx, 0U) >= 0);
        detbus_run_result_t res = detbus_sim_run(sim);
        TEST_CHECK(res.status == DETBUS_OK);
        if (ctx.device_saw_stale) {
            caught = true;
        }
        detbus_sim_destroy(sim);
    }
    TEST_CHECK(caught);

    /* With wmb(), device ALWAYS sees 0x12345678! */
    for (uint64_t seed = 1U; seed <= 30U; ++seed) {
        detbus_config_t cfg = detbus_config_default();
        cfg.store_drain_prob_ppm = 0U;
        detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
        TEST_CHECK(detbus_vbus_register_shm(detbus_sim_vbus(sim), "coh", TEST_SHM_COH, 4096U, true) == DETBUS_OK);

        wmb_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.use_wmb = true;
        detbus_event_init(&ctx.doorbell);

        TEST_CHECK(detbus_sim_spawn(sim, "host", DETBUS_AGENT_HOST, wmb_host, &ctx, 0U) >= 0);
        TEST_CHECK(detbus_sim_spawn(sim, "dev", DETBUS_AGENT_DEVICE, wmb_device, &ctx, 0U) >= 0);
        detbus_run_result_t res = detbus_sim_run(sim);
        TEST_CHECK(res.status == DETBUS_OK);
        TEST_CHECK(!ctx.device_saw_stale);
        detbus_sim_destroy(sim);
    }
}

static void nc_test_fiber(detbus_sim_t *sim, void *arg) {
    (void)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);

    /* Host reads initial 0 -> caches line 0 as valid. */
    TEST_CHECK(detbus_vbus_shm_read32(bus, DETBUS_AGENT_HOST, TEST_SHM_NC) == 0U);

    /* Device writes 0xABCD1234 and flushes to RAM. */
    detbus_vbus_shm_write32(bus, DETBUS_AGENT_DEVICE, TEST_SHM_NC, 0xABCD1234U);
    detbus_vbus_dma_flush(bus, DETBUS_AGENT_DEVICE, TEST_SHM_NC, 4U);

    /* Host reads WITHOUT dma_inv -> sees STALE cached 0! */
    TEST_CHECK(detbus_vbus_shm_read32(bus, DETBUS_AGENT_HOST, TEST_SHM_NC) == 0U);

    /* Host calls dma_inv -> now reads fresh 0xABCD1234 from RAM! */
    detbus_vbus_dma_inv(bus, DETBUS_AGENT_HOST, TEST_SHM_NC, 4U);
    TEST_CHECK(detbus_vbus_shm_read32(bus, DETBUS_AGENT_HOST, TEST_SHM_NC) == 0xABCD1234U);
}

static void test_non_coherent_cache(void) {
    detbus_config_t cfg = detbus_config_default();
    detbus_sim_t *sim = detbus_sim_create(99U, &cfg);
    TEST_CHECK(detbus_vbus_register_shm(detbus_sim_vbus(sim), "nc", TEST_SHM_NC, 4096U, false) == DETBUS_OK);
    TEST_CHECK(detbus_sim_spawn(sim, "nc_test", DETBUS_AGENT_HOST, nc_test_fiber, NULL, 0U) >= 0);

    detbus_run_result_t res = detbus_sim_run(sim);
    TEST_CHECK(res.status == DETBUS_OK);
    detbus_sim_destroy(sim);
}

static void false_sharing_fiber(detbus_sim_t *sim, void *arg) {
    (void)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);

    /* Host writes offset 0 and Device writes offset 16 inside the SAME 64B cache line! */
    detbus_vbus_shm_write32(bus, DETBUS_AGENT_HOST, TEST_SHM_NC + 0U, 0x1111U);
    detbus_vbus_wmb(bus, DETBUS_AGENT_HOST);
    detbus_vbus_shm_write32(bus, DETBUS_AGENT_DEVICE, TEST_SHM_NC + 16U, 0x2222U);
    detbus_vbus_wmb(bus, DETBUS_AGENT_DEVICE);
}

static void test_false_sharing_detection(void) {
    detbus_config_t cfg = detbus_config_default();
    cfg.detect_false_sharing = true;
    detbus_sim_t *sim = detbus_sim_create(123U, &cfg);
    TEST_CHECK(detbus_vbus_register_shm(detbus_sim_vbus(sim), "nc", TEST_SHM_NC, 4096U, false) == DETBUS_OK);
    TEST_CHECK(detbus_sim_spawn(sim, "fs", DETBUS_AGENT_HOST, false_sharing_fiber, NULL, 0U) >= 0);

    detbus_run_result_t res = detbus_sim_run(sim);
    TEST_CHECK(res.status == DETBUS_ERR_CACHE_CONFLICT);
    detbus_sim_destroy(sim);
}

int main(void) {
    test_store_buffer_missing_wmb();
    test_non_coherent_cache();
    test_false_sharing_detection();
    printf("[test_vbus] ALL PASSED\n");
    return 0;
}
