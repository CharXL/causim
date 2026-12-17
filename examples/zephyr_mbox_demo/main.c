#include "detbus/detbus.h"
#include "detbus_zephyr_adapter.h"
#include "demo_mbox_fw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct demo_mbox_hw {
    uint32_t         rx_db;
    uint32_t         tx_db;
    uint32_t         irq_stat;
    demo_mbox_shm_t *shm;
    detbus_event_t   host_rsp_ev;
    uint32_t         total_msgs;
} demo_mbox_hw_t;

static uint32_t demo_mbox_mmio_read(detbus_sim_t *sim, uint64_t off, void *arg) {
    (void)sim;
    const demo_mbox_hw_t *hw = (const demo_mbox_hw_t *)arg;
    switch (off) {
        case DEMO_MBOX_REG_RX_DB:    return hw->rx_db;
        case DEMO_MBOX_REG_TX_DB:    return hw->tx_db;
        case DEMO_MBOX_REG_IRQ_STAT: return hw->irq_stat;
        default:                     return 0U;
    }
}

static void demo_mbox_mmio_write(detbus_sim_t *sim, uint64_t off, uint32_t val, void *arg) {
    demo_mbox_hw_t *hw = (demo_mbox_hw_t *)arg;
    switch (off) {
        case DEMO_MBOX_REG_RX_DB:
            hw->rx_db = val;
            hw->irq_stat |= 1U;
            detbus_virq_raise(detbus_sim_virq(sim), DEMO_MBOX_IRQ_RX_VEC);
            break;
        case DEMO_MBOX_REG_TX_DB:
            hw->tx_db = val;
            detbus_sim_signal_event(sim, &hw->host_rsp_ev);
            break;
        case DEMO_MBOX_REG_IRQ_CLR:
            hw->irq_stat &= ~val;
            break;
        default:
            break;
    }
}

static void chaos_host_fiber(detbus_sim_t *sim, void *arg) {
    demo_mbox_hw_t *hw = (demo_mbox_hw_t *)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    demo_mbox_shm_t *shm = hw->shm;

    uint32_t sent = 0U;
    uint32_t received = 0U;

    while (received < hw->total_msgs) {
        while (sent < hw->total_msgs && (sent - received) < DEMO_MBOX_RING_LEN) {
            uint32_t slot = shm->req_tail & DEMO_MBOX_RING_MASK;
            uint32_t seq = sent + 1U;
            shm->req[slot].seq = seq;
            shm->req[slot].opcode = (seq & 3U) + 1U;
            shm->req[slot].arg = seq * 0x1111U;
            shm->req[slot].result = 0U;

            detbus_vbus_mb(bus, DETBUS_AGENT_HOST);
            shm->req_tail = shm->req_tail + 1U;
            sent++;

            detbus_vbus_mmio_write32(bus, DETBUS_AGENT_HOST,
                                     DEMO_MBOX_REG_BASE + DEMO_MBOX_REG_RX_DB, shm->req_tail);

            if (detbus_prng_chance_ppm(detbus_sim_prng(sim), 350000U)) {
                break;
            }
        }

        while (shm->rsp_head != shm->rsp_tail) {
            uint32_t rslot = shm->rsp_head & DEMO_MBOX_RING_MASK;
            demo_mbox_msg_t rsp = shm->rsp[rslot];
            uint32_t exp_seq = received + 1U;
            uint32_t exp_op = (exp_seq & 3U) + 1U;
            uint32_t exp_res = ((exp_seq * 0x1111U) ^ 0x5A5AA5A5U) + exp_op;

            if (rsp.seq != exp_seq || rsp.result != exp_res) {
                detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                                "Mbox response mismatch: got seq=%u res=0x%x (exp seq=%u res=0x%x)",
                                rsp.seq, rsp.result, exp_seq, exp_res);
                return;
            }
            shm->rsp_head = shm->rsp_head + 1U;
            received++;
            detbus_sim_mark_progress(sim);
        }

        if (received < sent) {
            (void)detbus_sim_wait_event(sim, &hw->host_rsp_ev, 500000U);
        }
    }
}

static detbus_run_result_t run_one_seed(uint64_t seed, const char *trace_path) {
    detbus_config_t cfg = detbus_config_default();
    cfg.enable_trace = (trace_path != NULL);

    detbus_sim_t *sim = detbus_sim_create(seed, &cfg);
    detbus_agent_id_t ag_fw = (detbus_agent_id_t)detbus_sim_register_agent(sim, "ZEPHYR_MBOX_FW", "device");
    detbus_zephyr_bind(sim, ag_fw);

    demo_mbox_hw_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.total_msgs = 20U;
    detbus_event_init(&hw.host_rsp_ev);

    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    (void)detbus_vbus_register_mmio(bus, "DEMO_MBOX_REGS", DEMO_MBOX_REG_BASE, DEMO_MBOX_REG_SIZE,
                                    demo_mbox_mmio_read, demo_mbox_mmio_write, &hw);
    (void)detbus_vbus_register_shm(bus, "DEMO_MBOX_SHM", DEMO_MBOX_SHM_BASE,
                                   sizeof(demo_mbox_shm_t), true);
    hw.shm = (demo_mbox_shm_t *)detbus_vbus_shm_host_ptr(bus, DEMO_MBOX_SHM_BASE,
                                                         sizeof(demo_mbox_shm_t));

    /* Stress unmodified Zephyr firmware with IRQ delays, 25% drops, and 15% storms! */
    detbus_irq_fault_cfg_t irq_cfg = detbus_irq_fault_default();
    irq_cfg.drop_prob_ppm = 250000U;
    irq_cfg.storm_prob_ppm = 150000U;
    detbus_virq_set_fault_cfg(detbus_sim_virq(sim), &irq_cfg);

    /* Boot unmodified Zephyr firmware! */
    (void)demo_mbox_fw_init((uintptr_t)DEMO_MBOX_REG_BASE, hw.shm);
    (void)detbus_sim_spawn(sim, "chaos_host", DETBUS_AGENT_HOST, chaos_host_fiber, &hw, 0U);

    detbus_run_result_t res = detbus_sim_run(sim);
    if (trace_path) {
        (void)detbus_trace_export_perfetto(detbus_sim_trace(sim), trace_path);
    }

    detbus_zephyr_unbind();
    detbus_sim_destroy(sim);
    return res;
}

int main(int argc, char **argv) {
    uint64_t seed = 1U;
    uint64_t fuzz = 1U;
    const char *trace_path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc) {
            fuzz = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        }
    }

    for (uint64_t i = 0; i < fuzz; ++i) {
        detbus_run_result_t res = run_one_seed(seed + i, (fuzz == 1U) ? trace_path : NULL);
        if (res.status != DETBUS_OK) {
            printf("[FAIL] seed=%llu status=%s steps=%llu reason=%s\n",
                   (unsigned long long)res.seed, detbus_status_str(res.status),
                   (unsigned long long)res.steps, res.reason);
            return 1;
        }
    }
    printf("[PASS] zephyr_mbox_demo seeds=%llu..%llu passed=%llu\n",
           (unsigned long long)seed, (unsigned long long)(seed + fuzz - 1U),
           (unsigned long long)fuzz);
    return 0;
}
