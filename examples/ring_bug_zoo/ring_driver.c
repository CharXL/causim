#include "ring_proto.h"

#include <stdio.h>
#include <string.h>

static void drv_cq_isr(causim_sim_t *sim, uint32_t vector, void *arg) {
    (void)vector;
    ring_zoo_ctx_t *ctx = (ring_zoo_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    uint32_t status = causim_vbus_mmio_read32(bus, CAUSIM_AGENT_HOST,
                                             RING_MMIO_BASE + REG_IRQ_STATUS);
    if (status & 0x1U) {
        causim_vbus_mmio_write32(bus, CAUSIM_AGENT_HOST,
                                RING_MMIO_BASE + REG_IRQ_ACK, status);
    }
    causim_sim_signal_event(sim, &ctx->drv_cq_ev);
}

static uint32_t drv_drain_cq(causim_sim_t *sim, ring_zoo_ctx_t *ctx) {
    causim_vbus_t *bus = causim_sim_vbus(sim);
    uint32_t hw_cq_tail = causim_vbus_mmio_read32(bus, CAUSIM_AGENT_HOST,
                                                 RING_MMIO_BASE + REG_CQ_TAIL);
    uint32_t drained = 0U;

    while (ctx->drv_cq_head != hw_cq_tail) {
        uint32_t cq_slot = ctx->drv_cq_head & RING_MASK;
        uint64_t cq_addr = RING_CQ_BASE + (uint64_t)cq_slot * RING_SLOT_STRIDE;

        if (ctx->mode != RING_MODE_BUG2_MISSING_DMA_SYNC) {
            causim_vbus_dma_inv(bus, CAUSIM_AGENT_HOST, cq_addr, sizeof(ring_cq_entry_t));
        }

        ring_cq_entry_t cpl;
        memset(&cpl, 0, sizeof(cpl));
        causim_vbus_shm_read(bus, CAUSIM_AGENT_HOST, cq_addr, &cpl, sizeof(cpl));
        causim_vbus_rmb(bus, CAUSIM_AGENT_HOST);

        uint32_t exp_crc = ring_calc_crc(cpl.magic, cpl.cmd_id, cpl.epoch, cpl.result);
        if (cpl.magic != RING_CPL_MAGIC || cpl.crc != exp_crc) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                           "Host read corrupt/stale CQ[%u]: magic=0x%08x cmd=%u crc=0x%08x "
                           "(exp=0x%08x) [missing dma_flush/dma_inv]",
                           cq_slot, cpl.magic, cpl.cmd_id, cpl.crc, exp_crc);
            return drained;
        }

        if (cpl.epoch != ctx->drv_epoch) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                           "Host read stale-epoch CQ[%u]: cpl.epoch=%u != drv_epoch=%u",
                           cq_slot, cpl.epoch, ctx->drv_epoch);
            return drained;
        }

        /* Verify completion matches an active inflight slot. */
        bool matched = false;
        for (uint32_t s = 0; s < RING_SIZE; ++s) {
            if (ctx->drv_inflight_busy[s] && ctx->drv_inflight_id[s] == cpl.cmd_id) {
                uint32_t exp_res = (cpl.cmd_id * 0x10101U) ^ 0xA5A55A5AU;
                if (cpl.result != exp_res) {
                    causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                                   "Host CQ result mismatch for cmd=%u: got=0x%08x exp=0x%08x",
                                   cpl.cmd_id, cpl.result, exp_res);
                    return drained;
                }
                ctx->drv_inflight_busy[s] = false;
                matched = true;
                break;
            }
        }
        if (!matched) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                           "Host received unexpected/duplicate completion for cmd_id=%u",
                           cpl.cmd_id);
            return drained;
        }

        ctx->drv_cq_head++;
        ctx->drv_completed++;
        drained++;
        causim_sim_mark_progress(sim);
    }

    return drained;
}

static void drv_perform_clean_reset(causim_sim_t *sim, ring_zoo_ctx_t *ctx) {
    causim_vbus_t *bus = causim_sim_vbus(sim);

    /* Quiesce: drain all inflight commands before triggering hot reset. */
    while (ctx->drv_completed < ctx->drv_submitted) {
        (void)drv_drain_cq(sim, ctx);
        if (ctx->drv_completed < ctx->drv_submitted) {
            (void)causim_sim_wait_event(sim, &ctx->drv_cq_ev, 500U);
        }
    }

    ctx->drv_epoch++;
    causim_vbus_mmio_write32(bus, CAUSIM_AGENT_HOST,
                            RING_MMIO_BASE + REG_CTRL_RESET, ctx->drv_epoch);
    (void)causim_sim_wait_event(sim, &ctx->drv_reset_done_ev, 0U);

    ctx->drv_sq_tail = 0U;
    ctx->drv_cq_head = 0U;
    memset(ctx->drv_inflight_busy, 0, sizeof(ctx->drv_inflight_busy));
}

static void drv_rogue_reset_fiber(causim_sim_t *sim, void *arg) {
    ring_zoo_ctx_t *ctx = (ring_zoo_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    /* BUG 5: Trigger hot reset concurrently without quiescing host_driver! */
    causim_sim_sleep_ns(sim, 80U + causim_prng_range(causim_sim_prng(sim), 150U));
    causim_vbus_mmio_write32(bus, CAUSIM_AGENT_HOST,
                            RING_MMIO_BASE + REG_CTRL_RESET, ctx->drv_epoch);
    (void)causim_sim_wait_event(sim, &ctx->drv_reset_done_ev, 2000U);
}

static void drv_submit_fiber(causim_sim_t *sim, void *arg) {
    ring_zoo_ctx_t *ctx = (ring_zoo_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    uint32_t next_cmd_id = 1U;
    uint32_t reset_point = ctx->total_cmds / 2U;
    bool did_clean_reset = false;

    while (ctx->drv_completed < ctx->total_cmds) {
        if (ctx->enable_reset_test && !did_clean_reset &&
            ctx->mode == RING_MODE_CLEAN &&
            ctx->drv_submitted >= reset_point) {
            did_clean_reset = true;
            drv_perform_clean_reset(sim, ctx);
        }

        /* Submit a batch while ring has space. */
        while (ctx->drv_submitted < ctx->total_cmds) {
            uint32_t inflight = ctx->drv_submitted - ctx->drv_completed;
            /* BUG 3: Off-by-one ring-full check allows overwriting an unconsumed slot! */
            uint32_t max_inflight = (ctx->mode == RING_MODE_BUG3_RING_WRAP_RACE)
                                        ? (RING_SIZE + 1U)
                                        : RING_SIZE;
            if (inflight >= max_inflight) {
                break;
            }

            uint32_t slot = ctx->drv_sq_tail & RING_MASK;
            uint64_t sq_addr = RING_SQ_BASE + (uint64_t)slot * RING_SLOT_STRIDE;
            uint32_t cmd_id = next_cmd_id++;

            if (ctx->drv_inflight_busy[slot] && ctx->mode != RING_MODE_BUG3_RING_WRAP_RACE) {
                causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                               "Driver attempted to reuse busy SQ slot %u", slot);
                return;
            }

            ring_sq_desc_t desc;
            memset(&desc, 0, sizeof(desc));
            desc.magic = RING_DESC_MAGIC;
            desc.cmd_id = cmd_id;
            desc.epoch = ctx->drv_epoch;
            desc.payload = cmd_id * 0x10101U;
            desc.crc = ring_calc_crc(desc.magic, desc.cmd_id, desc.epoch, desc.payload);

            causim_vbus_shm_write(bus, CAUSIM_AGENT_HOST, sq_addr, &desc, sizeof(desc));

            /* BUG 1: Forget wmb() before ringing MMIO doorbell! */
            if (ctx->mode != RING_MODE_BUG1_MISSING_WMB) {
                causim_vbus_wmb(bus, CAUSIM_AGENT_HOST);
            }

            ctx->drv_inflight_id[slot] = cmd_id;
            ctx->drv_inflight_busy[slot] = true;
            ctx->drv_sq_tail++;
            ctx->drv_submitted++;

            causim_vbus_mmio_write32(bus, CAUSIM_AGENT_HOST,
                                    RING_MMIO_BASE + REG_SQ_DOORBELL, ctx->drv_sq_tail);

            /* In BUG 3, push aggressively to force ring wrap before draining. */
            if (ctx->mode != RING_MODE_BUG3_RING_WRAP_RACE &&
                causim_prng_chance_ppm(causim_sim_prng(sim), 300000U)) {
                break;
            }
        }

        (void)drv_drain_cq(sim, ctx);

        if (ctx->drv_completed < ctx->drv_submitted) {
            /* BUG 4: Infinite wait with no timeout/poll fallback hangs forever if IRQ drops! */
            uint64_t wait_timeout = (ctx->mode == RING_MODE_BUG4_LOST_IRQ_HANG) ? 0U : 500U;
            (void)causim_sim_wait_event(sim, &ctx->drv_cq_ev, wait_timeout);
            (void)drv_drain_cq(sim, ctx);
        }
    }
}

static bool ring_pointer_invariant(causim_sim_t *sim, void *arg,
                                   char *err_buf, size_t err_buf_sz) {
    (void)sim;
    const ring_zoo_ctx_t *ctx = (const ring_zoo_ctx_t *)arg;

    uint32_t inflight = ctx->drv_submitted - ctx->drv_completed;
    if (inflight > RING_SIZE) {
        snprintf(err_buf, err_buf_sz,
                 "Ring overflow: inflight=%u exceeds RING_SIZE=%u (wrap race)",
                 inflight, RING_SIZE);
        return false;
    }
    if (ctx->fw_sq_head > ctx->fw_sq_doorbell) {
        snprintf(err_buf, err_buf_sz,
                 "Device SQ head (%u) overtook doorbell (%u)",
                 ctx->fw_sq_head, ctx->fw_sq_doorbell);
        return false;
    }
    return true;
}

void ring_drv_register(causim_sim_t *sim, ring_zoo_ctx_t *ctx) {
    ctx->drv_epoch = 1U;
    causim_event_init(&ctx->drv_cq_ev);
    causim_event_init(&ctx->drv_reset_done_ev);

    (void)causim_virq_register(causim_sim_virq(sim), IRQ_VEC_CQ, drv_cq_isr, ctx);
    (void)causim_checker_add_invariant(causim_sim_checker(sim),
                                      "ring_bounds", ring_pointer_invariant, ctx);

    (void)causim_sim_spawn(sim, "host_driver", CAUSIM_AGENT_HOST,
                          drv_submit_fiber, ctx, 0U);

    if (ctx->mode == RING_MODE_BUG5_RESET_RACE) {
        (void)causim_sim_spawn(sim, "rogue_reset", CAUSIM_AGENT_HOST,
                              drv_rogue_reset_fiber, ctx, 0U);
    }
}

const char *ring_bug_mode_name(ring_bug_mode_t mode) {
    switch (mode) {
        case RING_MODE_CLEAN:                 return "clean";
        case RING_MODE_BUG1_MISSING_WMB:      return "bug1_missing_wmb";
        case RING_MODE_BUG2_MISSING_DMA_SYNC: return "bug2_missing_dma_sync";
        case RING_MODE_BUG3_RING_WRAP_RACE:   return "bug3_ring_wrap_race";
        case RING_MODE_BUG4_LOST_IRQ_HANG:    return "bug4_lost_irq_hang";
        case RING_MODE_BUG5_RESET_RACE:       return "bug5_reset_race";
        default:                              return "unknown";
    }
}

causim_run_result_t ring_zoo_run(uint64_t seed, ring_bug_mode_t mode,
                                const char *perfetto_json_path) {
    causim_config_t cfg = causim_config_default();
    cfg.max_steps = 30000U;
    cfg.livelock_step_limit = 4000U;
    cfg.enable_trace = (perfetto_json_path != NULL);

    causim_sim_t *sim = causim_sim_create(seed, &cfg);
    ring_zoo_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mode = mode;
    ctx.total_cmds = 24U;
    ctx.enable_reset_test = true;

    causim_vbus_t *bus = causim_sim_vbus(sim);
    /* SQ is Coherent (isolates Store Buffer / wmb()), CQ is Non-Coherent (tests DMA flush/inv). */
    (void)causim_vbus_register_shm(bus, "SQ_RING", RING_SQ_BASE,
                                  RING_SIZE * RING_SLOT_STRIDE, true);
    (void)causim_vbus_register_shm(bus, "CQ_RING", RING_CQ_BASE,
                                  RING_SIZE * RING_SLOT_STRIDE, false);

    causim_irq_fault_cfg_t irq_cfg = causim_irq_fault_default();
    irq_cfg.delay_min_ns = 10U;
    irq_cfg.delay_max_ns = 120U;
    irq_cfg.storm_prob_ppm = 150000U; /* 15% IRQ storm even in clean mode! */
    irq_cfg.storm_max_burst = 2U;
    if (mode == RING_MODE_CLEAN || mode == RING_MODE_BUG4_LOST_IRQ_HANG) {
        irq_cfg.drop_prob_ppm = 300000U; /* 30% IRQ drop: clean recovers, bug4 hangs! */
    }
    causim_virq_set_fault_cfg(causim_sim_virq(sim), &irq_cfg);

    ring_fw_register(sim, &ctx);
    ring_drv_register(sim, &ctx);

    causim_run_result_t res = causim_sim_run(sim);

    if (perfetto_json_path != NULL) {
        (void)causim_trace_export_perfetto(causim_sim_trace(sim), perfetto_json_path);
    }

    causim_sim_destroy(sim);
    return res;
}
