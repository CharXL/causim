#include "ring_proto.h"

#include <stdio.h>
#include <string.h>

static uint32_t fw_mmio_read(detbus_sim_t *sim, uint64_t off, void *arg) {
    (void)sim;
    ring_zoo_ctx_t *ctx = (ring_zoo_ctx_t *)arg;
    switch (off) {
        case REG_SQ_DOORBELL: return ctx->fw_sq_doorbell;
        case REG_CQ_TAIL:     return ctx->fw_cq_tail;
        case REG_IRQ_STATUS:  return ctx->fw_irq_status;
        case REG_DEV_STATUS:  return ctx->fw_status;
        case REG_SQ_HEAD:     return ctx->fw_sq_head;
        default:              return 0U;
    }
}

static void fw_mmio_write(detbus_sim_t *sim, uint64_t off, uint32_t val, void *arg) {
    ring_zoo_ctx_t *ctx = (ring_zoo_ctx_t *)arg;
    detbus_checker_t *chk = detbus_sim_checker(sim);

    switch (off) {
        case REG_SQ_DOORBELL:
            if (ctx->fw_status == DEV_STATUS_RESETTING) {
                /* Ringing doorbell while device is resetting violates hardware protocol FSM! */
                (void)detbus_checker_fsm_transition(chk, ctx->dev_fsm_id, DEV_FSM_BUSY);
                return;
            }
            ctx->fw_sq_doorbell = val;
            detbus_sim_signal_event(sim, &ctx->fw_wake_ev);
            break;

        case REG_IRQ_ACK:
            ctx->fw_irq_status &= ~val;
            break;

        case REG_CTRL_RESET:
            ctx->fw_epoch = val;
            ctx->fw_reset_req = true;
            ctx->fw_status = DEV_STATUS_RESETTING;
            (void)detbus_checker_fsm_transition(chk, ctx->dev_fsm_id, DEV_FSM_RESETTING);
            detbus_sim_signal_event(sim, &ctx->fw_wake_ev);
            break;

        default:
            break;
    }
}

static void fw_loop_fiber(detbus_sim_t *sim, void *arg) {
    ring_zoo_ctx_t *ctx = (ring_zoo_ctx_t *)arg;
    detbus_vbus_t *bus = detbus_sim_vbus(sim);
    detbus_virq_t *virq = detbus_sim_virq(sim);
    detbus_checker_t *chk = detbus_sim_checker(sim);

    for (;;) {
        if (ctx->fw_reset_req) {
            /* Simulate hardware reset latency (200 ns). */
            detbus_sim_sleep_ns(sim, 200U);
            ctx->fw_sq_head = 0U;
            ctx->fw_sq_doorbell = 0U;
            ctx->fw_cq_tail = 0U;
            ctx->fw_irq_status = 0U;
            ctx->fw_reset_req = false;
            ctx->fw_status = DEV_STATUS_READY;
            (void)detbus_checker_fsm_transition(chk, ctx->dev_fsm_id, DEV_FSM_READY);
            detbus_sim_signal_event(sim, &ctx->drv_reset_done_ev);
            continue;
        }

        if (ctx->fw_sq_head == ctx->fw_sq_doorbell) {
            (void)detbus_sim_wait_event(sim, &ctx->fw_wake_ev, 0U);
            continue;
        }

        (void)detbus_checker_fsm_transition(chk, ctx->dev_fsm_id, DEV_FSM_BUSY);

        uint32_t slot = ctx->fw_sq_head & RING_MASK;
        uint64_t sq_addr = RING_SQ_BASE + (uint64_t)slot * RING_SLOT_STRIDE;

        ring_sq_desc_t desc;
        memset(&desc, 0, sizeof(desc));
        detbus_vbus_rmb(bus, DETBUS_AGENT_DEVICE);
        detbus_vbus_shm_read(bus, DETBUS_AGENT_DEVICE, sq_addr, &desc, sizeof(desc));

        uint32_t exp_crc = ring_calc_crc(desc.magic, desc.cmd_id, desc.epoch, desc.payload);
        if (desc.magic != RING_DESC_MAGIC || desc.crc != exp_crc) {
            detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                           "FW read corrupt/stale SQ[%u]: magic=0x%08x cmd=%u crc=0x%08x (exp=0x%08x) "
                           "[likely missing wmb() or ring wrap overwrite]",
                           slot, desc.magic, desc.cmd_id, desc.crc, exp_crc);
            return;
        }

        if (desc.epoch != ctx->fw_epoch) {
            detbus_sim_fail(sim, DETBUS_ERR_INVARIANT,
                           "FW read stale-epoch SQ[%u]: desc.epoch=%u != fw_epoch=%u",
                           slot, desc.epoch, ctx->fw_epoch);
            return;
        }

        /* Simulate short compute/DMA work time. */
        detbus_sim_sleep_ns(sim, 30U + detbus_prng_range(detbus_sim_prng(sim), 50U));

        /* Check if a reset interrupted mid-command. */
        if (ctx->fw_reset_req) {
            continue;
        }

        /* Produce completion into Non-Coherent CQ slot. */
        uint32_t cq_slot = ctx->fw_cq_tail & RING_MASK;
        uint64_t cq_addr = RING_CQ_BASE + (uint64_t)cq_slot * RING_SLOT_STRIDE;

        ring_cq_entry_t cpl;
        memset(&cpl, 0, sizeof(cpl));
        cpl.magic = RING_CPL_MAGIC;
        cpl.cmd_id = desc.cmd_id;
        cpl.epoch = ctx->fw_epoch;
        cpl.result = desc.payload ^ 0xA5A55A5AU;
        cpl.crc = ring_calc_crc(cpl.magic, cpl.cmd_id, cpl.epoch, cpl.result);

        detbus_vbus_shm_write(bus, DETBUS_AGENT_DEVICE, cq_addr, &cpl, sizeof(cpl));
        detbus_vbus_wmb(bus, DETBUS_AGENT_DEVICE);

        if (ctx->mode != RING_MODE_BUG2_MISSING_DMA_SYNC) {
            detbus_vbus_dma_flush(bus, DETBUS_AGENT_DEVICE, cq_addr, sizeof(cpl));
        }

        ctx->fw_sq_head++;
        ctx->fw_cq_tail++;
        ctx->fw_irq_status |= 0x1U;

        (void)detbus_checker_fsm_transition(chk, ctx->dev_fsm_id, DEV_FSM_READY);
        detbus_virq_raise(virq, IRQ_VEC_CQ);
    }
}

void ring_fw_register(detbus_sim_t *sim, ring_zoo_ctx_t *ctx) {
    static const detbus_fsm_edge_t dev_edges[] = {
        { DEV_FSM_READY,     DEV_FSM_BUSY      },
        { DEV_FSM_BUSY,      DEV_FSM_READY     },
        { DEV_FSM_READY,     DEV_FSM_RESETTING },
        { DEV_FSM_BUSY,      DEV_FSM_RESETTING },
        { DEV_FSM_RESETTING, DEV_FSM_READY     }
    };

    ctx->fw_status = DEV_STATUS_READY;
    ctx->fw_epoch = 1U;
    detbus_event_init(&ctx->fw_wake_ev);

    ctx->dev_fsm_id = detbus_checker_register_fsm(
        detbus_sim_checker(sim), "device_fsm", DEV_FSM_READY,
        dev_edges, sizeof(dev_edges) / sizeof(dev_edges[0]));

    (void)detbus_vbus_register_mmio(detbus_sim_vbus(sim), "BAR0",
                                   RING_MMIO_BASE, RING_MMIO_SIZE,
                                   fw_mmio_read, fw_mmio_write, ctx);

    (void)detbus_sim_spawn_daemon(sim, "dev_firmware", DETBUS_AGENT_DEVICE,
                                 fw_loop_fiber, ctx, 0U);
}
