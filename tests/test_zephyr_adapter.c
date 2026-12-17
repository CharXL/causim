#include "detbus/detbus.h"
#include "detbus_zephyr_adapter.h"
#include "demo_mbox_fw.h"
#include "test_common.h"

#include <stdio.h>
#include <string.h>

typedef struct test_hw {
    uint32_t         rx_db;
    uint32_t         tx_db;
    uint32_t         irq_stat;
    demo_mbox_shm_t *shm;
    detbus_event_t   host_ev;
} test_hw_t;

static uint32_t hw_rd(detbus_sim_t *sim, uint64_t off, void *arg) {
    (void)sim;
    const test_hw_t *hw = (const test_hw_t *)arg;
    if (off == DEMO_MBOX_REG_RX_DB)    return hw->rx_db;
    if (off == DEMO_MBOX_REG_TX_DB)    return hw->tx_db;
    if (off == DEMO_MBOX_REG_IRQ_STAT) return hw->irq_stat;
    return 0U;
}

static void hw_wr(detbus_sim_t *sim, uint64_t off, uint32_t val, void *arg) {
    test_hw_t *hw = (test_hw_t *)arg;
    if (off == DEMO_MBOX_REG_RX_DB) {
        hw->rx_db = val;
        hw->irq_stat |= 1U;
        detbus_virq_raise(detbus_sim_virq(sim), DEMO_MBOX_IRQ_RX_VEC);
    } else if (off == DEMO_MBOX_REG_TX_DB) {
        hw->tx_db = val;
        detbus_sim_signal_event(sim, &hw->host_ev);
    } else if (off == DEMO_MBOX_REG_IRQ_CLR) {
        hw->irq_stat &= ~val;
    }
}

static void host_driver(detbus_sim_t *sim, void *arg) {
    test_hw_t *hw = (test_hw_t *)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    demo_mbox_shm_t *shm = hw->shm;

    uint32_t sent = 0U;
    uint32_t recv = 0U;
    const uint32_t total = 16U;

    while (recv < total) {
        while (sent < total && (sent - recv) < DEMO_MBOX_RING_LEN) {
            uint32_t slot = shm->req_tail & DEMO_MBOX_RING_MASK;
            uint32_t seq = sent + 1U;
            shm->req[slot].seq = seq;
            shm->req[slot].opcode = 7U;
            shm->req[slot].arg = seq * 13U;
            detbus_vbus_mb(bus, DETBUS_AGENT_HOST);
            shm->req_tail = shm->req_tail + 1U;
            sent++;
            detbus_vbus_mmio_write32(bus, DETBUS_AGENT_HOST,
                                     DEMO_MBOX_REG_BASE + DEMO_MBOX_REG_RX_DB, shm->req_tail);
        }
        while (shm->rsp_head != shm->rsp_tail) {
            uint32_t slot = shm->rsp_head & DEMO_MBOX_RING_MASK;
            demo_mbox_msg_t r = shm->rsp[slot];
            uint32_t exp_seq = recv + 1U;
            TEST_CHECK(r.seq == exp_seq);
            TEST_CHECK(r.result == (((exp_seq * 13U) ^ 0x5A5AA5A5U) + 7U));
            shm->rsp_head = shm->rsp_head + 1U;
            recv++;
            detbus_sim_mark_progress(sim);
        }
        if (recv < sent) {
            (void)detbus_sim_wait_event(sim, &hw->host_ev, 500000U);
        }
    }
}

int main(void) {
    for (uint64_t seed = 1U; seed <= 50U; ++seed) {
        detbus_config_t cfg = detbus_config_default();
        cfg.enable_trace = (seed == 1U);
        detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
        detbus_agent_id_t fw_ag = (detbus_agent_id_t)detbus_sim_register_agent(sim, "ZEPHYR_FW", "device");
        detbus_zephyr_bind(sim, fw_ag);

        test_hw_t hw;
        memset(&hw, 0, sizeof(hw));
        detbus_event_init(&hw.host_ev);

        detbus_vbus_t *bus = detbus_sim_vbus(sim);
        TEST_CHECK(detbus_vbus_register_mmio(bus, "DEMO_MBOX_REGS", DEMO_MBOX_REG_BASE,
                                             DEMO_MBOX_REG_SIZE, hw_rd, hw_wr, &hw) == DETBUS_OK);
        TEST_CHECK(detbus_vbus_register_shm(bus, "DEMO_MBOX_SHM", DEMO_MBOX_SHM_BASE,
                                            sizeof(demo_mbox_shm_t), true) == DETBUS_OK);
        hw.shm = (demo_mbox_shm_t *)detbus_vbus_shm_host_ptr(bus, DEMO_MBOX_SHM_BASE,
                                                             sizeof(demo_mbox_shm_t));
        TEST_CHECK(hw.shm != NULL);

        detbus_irq_fault_cfg_t icfg = detbus_irq_fault_default();
        icfg.drop_prob_ppm = 250000U;
        icfg.storm_prob_ppm = 150000U;
        detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &icfg);

        TEST_CHECK(demo_mbox_fw_init((uintptr_t)DEMO_MBOX_REG_BASE, hw.shm) == 0);
        TEST_CHECK(detbus_sim_spawn(sim, "host", DETBUS_AGENT_HOST, host_driver, &hw, 0U) >= 0);

        detbus_run_result_t res = detbus_sim_run(sim);
        TEST_CHECK(res.status == DETBUS_OK);

        if (seed == 1U) {
            TEST_CHECK(detbus_trace_export_perfetto(detbus_sim_trace(sim), "test_zephyr.json") == DETBUS_OK);
            FILE *fp = fopen("test_zephyr.json", "r");
            TEST_CHECK(fp != NULL);
            fseek(fp, 0, SEEK_END);
            long sz = ftell(fp);
            TEST_CHECK(sz > 500L);
            fclose(fp);
            remove("test_zephyr.json");
        }

        detbus_zephyr_unbind();
        detbus_sim_destroy(sim);
    }

    printf("[test_zephyr_adapter] ALL PASSED (50/50 seeds, 0-modification Zephyr firmware)\n");
    return 0;
}
