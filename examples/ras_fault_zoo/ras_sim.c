#include "ras_proto.h"

#include <stdio.h>
#include <string.h>

typedef struct ras_job {
    uint32_t job_id;
    bool     poisoned;
    uint64_t poison_flow_id;
    bool     done;
    bool     aborted;
} ras_job_t;

typedef struct ras_ctx {
    ras_bug_mode_t mode;

    /* Dynamically registered SoC IP agents */
    causim_agent_id_t ag_host;
    causim_agent_id_t ag_pcie;
    causim_agent_id_t ag_ras_fw;
    causim_agent_id_t ag_hbm0;
    causim_agent_id_t ag_dma0;
    causim_agent_id_t ag_npu0;
    causim_agent_id_t ag_npu1;

    int ras_fsm_id;

    /* Error Record Ring (Non-Coherent SHM) */
    uint32_t err_tail;
    uint32_t err_head;
    uint32_t err_seq;
    uint32_t irq_status;
    uint64_t ce_total;
    uint64_t ue_injected;
    uint64_t ue_reported_to_host;
    uint64_t ue_dropped_by_fw;

    /* Pending fault signals to RAS_FW */
    bool     pending_ce;
    uint32_t pending_ce_burst;
    bool     pending_ue;
    uint64_t pending_ue_flow;
    causim_agent_id_t pending_ue_src;
    bool     pending_aer;
    uint64_t pending_aer_flow;
    bool     pending_host_reset;

    causim_event_t fw_ev;
    causim_event_t host_irq_ev;
    causim_event_t dma_ev;
    causim_event_t npu0_ev;
    causim_event_t job_done_ev;

    /* Compute0 job pipeline & Compute1 independent liveness */
    ras_job_t active_job;
    bool      job_at_dma;
    bool      job_at_npu0;
    bool      sdc_detected;
    uint32_t  core0_completed;
    uint32_t  core0_aborted;
    uint32_t  core1_completed;
    uint32_t  core1_target;
    bool      core0_done;
    bool      fault_scenario_done;
} ras_ctx_t;

static uint32_t ras_mmio_read(causim_sim_t *sim, uint64_t off, void *arg) {
    (void)sim;
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    switch (off) {
        case RAS_REG_ERR_TAIL:   return ctx->err_tail;
        case RAS_REG_ERR_HEAD:   return ctx->err_head;
        case RAS_REG_IRQ_STATUS: return ctx->irq_status;
        default:                 return 0U;
    }
}

static void ras_mmio_write(causim_sim_t *sim, uint64_t off, uint32_t val, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_checker_t *chk = causim_sim_checker(sim);

    switch (off) {
        case RAS_REG_ERR_HEAD:
            ctx->err_head = val;
            break;
        case RAS_REG_IRQ_ACK:
            ctx->irq_status &= ~val;
            break;
        case RAS_REG_CMD_RESET:
            if (causim_checker_fsm_state(chk, ctx->ras_fsm_id) == RAS_FSM_CONTAINING &&
                ctx->mode == RAS_MODE_BUG3_CASCADE_RESET_FSM) {
                /* Uncoordinated reset while RAS_FW is still containing triggers FSM violation! */
                (void)causim_checker_fsm_transition(chk, ctx->ras_fsm_id, RAS_FSM_RESETTING);
                return;
            }
            ctx->pending_host_reset = true;
            causim_sim_signal_event(sim, &ctx->fw_ev);
            break;
        default:
            break;
    }
}

static bool fw_push_err_record(causim_sim_t *sim, ras_ctx_t *ctx,
                               ras_err_sev_t sev, causim_agent_id_t src,
                               uint64_t flow_id, uint32_t count) {
    causim_vbus_t *bus = causim_sim_vbus(sim);
    causim_trace_t *tr = causim_sim_trace(sim);

    uint32_t used = ctx->err_tail - ctx->err_head;
    /* Clean firmware reserves the last slot exclusively for fatal UE/AER so CE storms
     * can never starve critical errors. BUG2 omits this reservation and drops UE! */
    uint32_t limit = RAS_ERR_RING_SLOTS;
    if (ctx->mode != RAS_MODE_BUG2_CE_STORM_DROP_UE && sev == RAS_SEV_CE) {
        limit = RAS_ERR_RING_SLOTS - 2U;
    }

    if (used >= limit) {
        if (sev == RAS_SEV_UE_POISON) {
            ctx->ue_dropped_by_fw++;
            causim_trace_counter(tr, ctx->ag_ras_fw, "ue_dropped", ctx->ue_dropped_by_fw);
        }
        return false;
    }

    uint32_t slot = ctx->err_tail & RAS_ERR_RING_MASK;
    uint64_t addr = RAS_ERR_RING_BASE + (uint64_t)slot * RAS_ERR_SLOT_STRIDE;

    ras_err_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic = RAS_ERR_MAGIC;
    rec.seq = ++ctx->err_seq;
    rec.severity = (uint32_t)sev;
    rec.src_agent = src;
    rec.flow_id = flow_id;
    rec.count = count;

    causim_vbus_shm_write(bus, ctx->ag_ras_fw, addr, &rec, sizeof(rec));
    causim_vbus_wmb(bus, ctx->ag_ras_fw);
    causim_vbus_dma_flush(bus, ctx->ag_ras_fw, addr, sizeof(rec));

    ctx->err_tail++;
    causim_trace_counter(tr, ctx->ag_ras_fw, "err_ring_depth", ctx->err_tail - ctx->err_head);
    ctx->irq_status |= 0x1U;
    causim_virq_raise(causim_sim_virq(sim), RAS_IRQ_VEC);
    return true;
}

static void ras_fw_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_trace_t *tr = causim_sim_trace(sim);
    causim_checker_t *chk = causim_sim_checker(sim);

    for (;;) {
        if (!ctx->pending_ce && !ctx->pending_ue && !ctx->pending_aer && !ctx->pending_host_reset) {
            (void)causim_sim_wait_event(sim, &ctx->fw_ev, 0U);
            continue;
        }

        if (ctx->pending_ce) {
            uint32_t burst = ctx->pending_ce_burst;
            ctx->pending_ce = false;
            ctx->pending_ce_burst = 0U;

            if (ctx->mode == RAS_MODE_BUG2_CE_STORM_DROP_UE) {
                /* Buggy firmware logs every single CE individually without coalescing,
                 * rapidly flooding the Error Record Ring! */
                for (uint32_t i = 0; i < burst; ++i) {
                    (void)fw_push_err_record(sim, ctx, RAS_SEV_CE, ctx->ag_hbm0, 0U, 1U);
                }
            } else {
                /* Clean firmware coalesces CE burst into one summary record. */
                (void)fw_push_err_record(sim, ctx, RAS_SEV_CE, ctx->ag_hbm0, 0U, burst);
            }
        }

        if (ctx->pending_ue) {
            uint64_t fid = ctx->pending_ue_flow;
            causim_agent_id_t src = ctx->pending_ue_src;
            ctx->pending_ue = false;

            if (causim_checker_fsm_state(chk, ctx->ras_fsm_id) == RAS_FSM_NORMAL) {
                (void)causim_checker_fsm_transition(chk, ctx->ras_fsm_id, RAS_FSM_CONTAINING);
            }

            causim_trace_flow_step(tr, fid, ctx->ag_ras_fw, "ras_fw_contain_ue");
            causim_sim_set_agent_health(sim, ctx->ag_dma0, CAUSIM_HEALTH_ISOLATED, fid, "domain_isolate");
            causim_sim_set_agent_health(sim, ctx->ag_npu0, CAUSIM_HEALTH_ISOLATED, fid, "domain_isolate");

            if (ctx->mode == RAS_MODE_BUG4_CONTAINMENT_BREACH) {
                /* BUG4: Collateral kill of healthy compute1 domain! */
                causim_sim_set_agent_health(sim, ctx->ag_npu1, CAUSIM_HEALTH_ISOLATED, fid, "collateral_kill");
            }

            /* Small containment delay creates realistic concurrency window for BUG3. */
            causim_sim_sleep_ns(sim, 80U);

            (void)fw_push_err_record(sim, ctx, RAS_SEV_UE_POISON, src, fid, 1U);
            if (causim_checker_fsm_state(chk, ctx->ras_fsm_id) == RAS_FSM_CONTAINING) {
                (void)causim_checker_fsm_transition(chk, ctx->ras_fsm_id, RAS_FSM_NORMAL);
            }
        }

        if (ctx->pending_aer) {
            uint64_t fid = ctx->pending_aer_flow;
            ctx->pending_aer = false;
            causim_trace_flow_step(tr, fid, ctx->ag_ras_fw, "ras_fw_log_aer");
            (void)fw_push_err_record(sim, ctx, RAS_SEV_PCI_AER, ctx->ag_pcie, fid, 1U);
        }

        if (ctx->pending_host_reset) {
            ctx->pending_host_reset = false;
            (void)causim_checker_fsm_transition(chk, ctx->ras_fsm_id, RAS_FSM_RESETTING);
            causim_sim_set_agent_health(sim, ctx->ag_hbm0, CAUSIM_HEALTH_RESETTING, 0U, "domain_reset");
            causim_sim_set_agent_health(sim, ctx->ag_dma0, CAUSIM_HEALTH_RESETTING, 0U, "domain_reset");
            causim_sim_set_agent_health(sim, ctx->ag_npu0, CAUSIM_HEALTH_RESETTING, 0U, "domain_reset");
            causim_sim_sleep_ns(sim, 120U);
            causim_sim_set_agent_health(sim, ctx->ag_hbm0, CAUSIM_HEALTH_HEALTHY, 0U, "recovered");
            causim_sim_set_agent_health(sim, ctx->ag_dma0, CAUSIM_HEALTH_HEALTHY, 0U, "recovered");
            causim_sim_set_agent_health(sim, ctx->ag_npu0, CAUSIM_HEALTH_HEALTHY, 0U, "recovered");
            (void)causim_checker_fsm_transition(chk, ctx->ras_fsm_id, RAS_FSM_NORMAL);
            causim_sim_mark_progress(sim);
        }
    }
}

static void hbm0_fault_injector_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_trace_t *tr = causim_sim_trace(sim);

    /* Phase 1: Inject ECC CE burst on HBM0 */
    causim_sim_sleep_ns(sim, 40U + causim_prng_range(causim_sim_prng(sim), 40U));
    uint32_t ce_burst = (ctx->mode == RAS_MODE_BUG2_CE_STORM_DROP_UE) ? 12U : 4U;
    ctx->ce_total += ce_burst;
    causim_sim_set_agent_health(sim, ctx->ag_hbm0, CAUSIM_HEALTH_DEGRADED_CE, 0U, "ecc_ce_burst");
    causim_trace_counter(tr, ctx->ag_hbm0, "hbm0_ce_total", ctx->ce_total);
    ctx->pending_ce = true;
    ctx->pending_ce_burst += ce_burst;
    causim_sim_signal_event(sim, &ctx->fw_ev);

    if (ctx->mode == RAS_MODE_BUG2_CE_STORM_DROP_UE) {
        /* Immediately follow CE storm with fatal UE before host drains the ring! */
        causim_sim_sleep_ns(sim, 15U);
        uint64_t fid = causim_trace_next_flow_id(tr);
        ctx->ue_injected++;
        causim_trace_flow_start(tr, fid, ctx->ag_hbm0, "hbm0_ecc_ue_after_storm");
        causim_sim_set_agent_health(sim, ctx->ag_hbm0, CAUSIM_HEALTH_FAULT_UE, fid, "ecc_ue_fatal");
        ctx->pending_ue = true;
        ctx->pending_ue_flow = fid;
        ctx->pending_ue_src = ctx->ag_hbm0;
        causim_sim_signal_event(sim, &ctx->fw_ev);
    }

    if (ctx->mode == RAS_MODE_BUG3_CASCADE_RESET_FSM) {
        /* Inject concurrent PCIe AER while HBM0 UE containment is running. */
        causim_sim_sleep_ns(sim, 60U);
        uint64_t aer_fid = causim_trace_next_flow_id(tr);
        causim_trace_flow_start(tr, aer_fid, ctx->ag_pcie, "pcie_aer_cascade");
        causim_sim_set_agent_health(sim, ctx->ag_pcie, CAUSIM_HEALTH_DEGRADED_CE, aer_fid, "pcie_aer");
        ctx->pending_aer = true;
        ctx->pending_aer_flow = aer_fid;
        causim_sim_signal_event(sim, &ctx->fw_ev);
    }

    ctx->fault_scenario_done = true;
}

static void dma_eng0_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_trace_t *tr = causim_sim_trace(sim);

    for (;;) {
        if (!ctx->job_at_dma) {
            (void)causim_sim_wait_event(sim, &ctx->dma_ev, 0U);
            continue;
        }
        ctx->job_at_dma = false;

        /* Job #2 hits a poisoned HBM0 cacheline (ECC UE)! */
        if (ctx->active_job.job_id == 2U) {
            uint64_t fid = causim_trace_next_flow_id(tr);
            ctx->active_job.poisoned = true;
            ctx->active_job.poison_flow_id = fid;
            ctx->ue_injected++;

            causim_trace_flow_start(tr, fid, ctx->ag_hbm0, "hbm0_ecc_ue_poison");
            causim_sim_set_agent_health(sim, ctx->ag_hbm0, CAUSIM_HEALTH_FAULT_UE, fid, "ecc_ue_poison");
            causim_trace_counter(tr, ctx->ag_hbm0, "hbm0_ue_total", ctx->ue_injected);

            causim_sim_sleep_ns(sim, 25U);
            causim_trace_flow_step(tr, fid, ctx->ag_dma0, "dma0_rx_poison");
            causim_sim_set_agent_health(sim, ctx->ag_dma0, CAUSIM_HEALTH_FAULT_UE, fid, "dma_poison");

            /* Notify RAS_FW about HBM0 UE */
            ctx->pending_ue = true;
            ctx->pending_ue_flow = fid;
            ctx->pending_ue_src = ctx->ag_hbm0;
            causim_sim_signal_event(sim, &ctx->fw_ev);
        } else {
            causim_sim_sleep_ns(sim, 20U);
        }

        ctx->job_at_npu0 = true;
        causim_sim_signal_event(sim, &ctx->npu0_ev);
    }
}

static void npu_core0_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_trace_t *tr = causim_sim_trace(sim);

    for (;;) {
        if (!ctx->job_at_npu0) {
            (void)causim_sim_wait_event(sim, &ctx->npu0_ev, 0U);
            continue;
        }
        ctx->job_at_npu0 = false;
        causim_sim_sleep_ns(sim, 30U);

        if (ctx->active_job.poisoned) {
            uint64_t fid = ctx->active_job.poison_flow_id;
            causim_trace_flow_step(tr, fid, ctx->ag_npu0, "npu0_consume_poison");
            causim_sim_set_agent_health(sim, ctx->ag_npu0, CAUSIM_HEALTH_FAULT_UE, fid, "npu0_poison");

            if (ctx->mode == RAS_MODE_BUG1_POISON_SDC) {
                /* BUG1: Fails to abort poisoned job, returning bogus SUCCESS to Host! */
                ctx->active_job.aborted = false;
                ctx->active_job.done = true;
                ctx->core0_completed++;
            } else {
                /* Clean core aborts poisoned job before Host consumes corrupted output. */
                ctx->active_job.aborted = true;
                ctx->active_job.done = true;
                ctx->core0_aborted++;
            }
        } else {
            ctx->active_job.aborted = false;
            ctx->active_job.done = true;
            ctx->core0_completed++;
        }

        causim_sim_signal_event(sim, &ctx->job_done_ev);
    }
}

static void npu_core1_healthy_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_trace_t *tr = causim_sim_trace(sim);

    /* Healthy compute1 domain must keep making progress regardless of compute0 UE! */
    while (ctx->core1_completed < ctx->core1_target) {
        causim_sim_sleep_ns(sim, 45U + causim_prng_range(causim_sim_prng(sim), 30U));
        if (causim_sim_get_agent_health(sim, ctx->ag_npu1) == CAUSIM_HEALTH_ISOLATED) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "Containment breach: healthy NPU_CORE1 (compute1) was isolated "
                            "by a compute0 fault");
            return;
        }
        ctx->core1_completed++;
        causim_trace_counter(tr, ctx->ag_npu1, "core1_jobs_ok", ctx->core1_completed);
        causim_sim_mark_progress(sim);
    }
}

static void host_ras_isr(causim_sim_t *sim, uint32_t vec, void *arg) {
    (void)vec;
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);
    uint32_t st = causim_vbus_mmio_read32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_IRQ_STATUS);
    if (st & 0x1U) {
        causim_vbus_mmio_write32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_IRQ_ACK, st);
    }
    causim_sim_signal_event(sim, &ctx->host_irq_ev);
}

static void host_drain_err_ring(causim_sim_t *sim, ras_ctx_t *ctx) {
    causim_vbus_t *bus = causim_sim_vbus(sim);
    causim_trace_t *tr = causim_sim_trace(sim);

    uint32_t tail = causim_vbus_mmio_read32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_ERR_TAIL);
    uint32_t head = causim_vbus_mmio_read32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_ERR_HEAD);

    while (head != tail) {
        uint32_t slot = head & RAS_ERR_RING_MASK;
        uint64_t addr = RAS_ERR_RING_BASE + (uint64_t)slot * RAS_ERR_SLOT_STRIDE;

        causim_vbus_dma_inv(bus, ctx->ag_host, addr, sizeof(ras_err_record_t));
        ras_err_record_t rec;
        memset(&rec, 0, sizeof(rec));
        causim_vbus_shm_read(bus, ctx->ag_host, addr, &rec, sizeof(rec));

        if (rec.magic != RAS_ERR_MAGIC) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "HOST_KMD read invalid Error Record magic=0x%08x at slot=%u",
                            rec.magic, slot);
            return;
        }

        if (rec.severity == RAS_SEV_UE_POISON) {
            ctx->ue_reported_to_host++;
            if (rec.flow_id != 0U) {
                causim_trace_flow_end(tr, rec.flow_id, ctx->ag_host, "host_kmd_ue_contained");
            }
            /* Trigger coordinated domain reset once containment finished. */
            causim_vbus_mmio_write32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_CMD_RESET, 1U);
        } else if (rec.severity == RAS_SEV_PCI_AER && rec.flow_id != 0U) {
            causim_trace_flow_end(tr, rec.flow_id, ctx->ag_host, "host_kmd_aer_handled");
        }

        head++;
        causim_vbus_mmio_write32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_ERR_HEAD, head);
        causim_sim_mark_progress(sim);
    }
}

static void host_rogue_cascade_reset_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_vbus_t *bus = causim_sim_vbus(sim);

    /* Wait until RAS_FW enters CONTAINING, then fire an uncoordinated host reset! */
    for (uint32_t tries = 0; tries < 40U; ++tries) {
        causim_sim_sleep_ns(sim, 20U);
        if (causim_checker_fsm_state(causim_sim_checker(sim), ctx->ras_fsm_id) == RAS_FSM_CONTAINING) {
            causim_vbus_mmio_write32(bus, ctx->ag_host, RAS_MMIO_BASE + RAS_REG_CMD_RESET, 1U);
            return;
        }
    }
}

static void host_kmd_fiber(causim_sim_t *sim, void *arg) {
    ras_ctx_t *ctx = (ras_ctx_t *)arg;
    causim_trace_t *tr = causim_sim_trace(sim);

    for (uint32_t j = 1U; j <= 4U; ++j) {
        /* Wait until compute0 domain is healthy before submitting next job. */
        while (causim_sim_get_agent_health(sim, ctx->ag_npu0) != CAUSIM_HEALTH_HEALTHY) {
            host_drain_err_ring(sim, ctx);
            (void)causim_sim_wait_event(sim, &ctx->host_irq_ev, 100U);
            host_drain_err_ring(sim, ctx);
        }

        memset(&ctx->active_job, 0, sizeof(ctx->active_job));
        ctx->active_job.job_id = j;
        ctx->job_at_dma = true;
        causim_sim_signal_event(sim, &ctx->dma_ev);

        while (!ctx->active_job.done) {
            (void)causim_sim_wait_event(sim, &ctx->job_done_ev, 100U);
            host_drain_err_ring(sim, ctx);
        }

        if (ctx->active_job.poisoned && !ctx->active_job.aborted) {
            /* Poison escaped all the way to Host as a "successful" job -> SDC! */
            causim_trace_flow_end(tr, ctx->active_job.poison_flow_id,
                                  ctx->ag_host, "host_kmd_sdc_escape");
            ctx->sdc_detected = true;
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "Silent Data Corruption (SDC): poisoned job #%u completed as SUCCESS",
                            j);
            return;
        }

        causim_sim_mark_progress(sim);
        host_drain_err_ring(sim, ctx);
    }

    /* Final drain window to catch any pending error records */
    for (uint32_t k = 0; k < 5U; ++k) {
        causim_sim_sleep_ns(sim, 60U);
        host_drain_err_ring(sim, ctx);
    }
    ctx->core0_done = true;
}

static bool ras_invariants(causim_sim_t *sim, void *arg, char *err_buf, size_t err_sz) {
    (void)sim;
    const ras_ctx_t *ctx = (const ras_ctx_t *)arg;

    if (ctx->sdc_detected) {
        snprintf(err_buf, err_sz, "Poisoned tensor escaped to Host (SDC)");
        return false;
    }
    if (ctx->ue_dropped_by_fw > 0U) {
        snprintf(err_buf, err_sz,
                 "Fatal UE Error Record dropped (%llu lost) due to CE storm ring overflow",
                 (unsigned long long)ctx->ue_dropped_by_fw);
        return false;
    }
    if ((ctx->err_tail - ctx->err_head) > RAS_ERR_RING_SLOTS) {
        snprintf(err_buf, err_sz, "Error Record Ring overflow");
        return false;
    }
    return true;
}

const char *ras_bug_mode_name(ras_bug_mode_t mode) {
    switch (mode) {
        case RAS_MODE_CLEAN:                   return "clean";
        case RAS_MODE_BUG1_POISON_SDC:         return "bug1_poison_sdc";
        case RAS_MODE_BUG2_CE_STORM_DROP_UE:   return "bug2_ce_storm_drop_ue";
        case RAS_MODE_BUG3_CASCADE_RESET_FSM:  return "bug3_cascade_reset_fsm";
        case RAS_MODE_BUG4_CONTAINMENT_BREACH: return "bug4_containment_breach";
        default:                               return "unknown";
    }
}

causim_run_result_t ras_zoo_run(uint64_t seed, ras_bug_mode_t mode,
                                const char *perfetto_json_path) {
    causim_config_t cfg = causim_config_default();
    cfg.max_steps = 30000U;
    cfg.livelock_step_limit = 4000U;
    cfg.enable_trace = (perfetto_json_path != NULL);

    causim_sim_t *sim = causim_sim_create(seed, &cfg);
    ras_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mode = mode;
    ctx.core1_target = 6U;

    /* Dynamically register 7 realistic SoC IP modules & their fault domains! */
    ctx.ag_host   = (causim_agent_id_t)causim_sim_register_agent(sim, "HOST_KMD",  "host");
    ctx.ag_pcie   = (causim_agent_id_t)causim_sim_register_agent(sim, "PCIE_EP",   "io");
    ctx.ag_ras_fw = (causim_agent_id_t)causim_sim_register_agent(sim, "RAS_FW",    "mgmt");
    ctx.ag_hbm0   = (causim_agent_id_t)causim_sim_register_agent(sim, "HBM0",      "mem0");
    ctx.ag_dma0   = (causim_agent_id_t)causim_sim_register_agent(sim, "DMA_ENG0",  "compute0");
    ctx.ag_npu0   = (causim_agent_id_t)causim_sim_register_agent(sim, "NPU_CORE0", "compute0");
    ctx.ag_npu1   = (causim_agent_id_t)causim_sim_register_agent(sim, "NPU_CORE1", "compute1");

    static const causim_fsm_edge_t ras_edges[] = {
        { RAS_FSM_NORMAL,     RAS_FSM_CONTAINING },
        { RAS_FSM_CONTAINING, RAS_FSM_NORMAL     },
        { RAS_FSM_NORMAL,     RAS_FSM_RESETTING  },
        { RAS_FSM_RESETTING,  RAS_FSM_NORMAL     }
    };
    ctx.ras_fsm_id = causim_checker_register_fsm(
        causim_sim_checker(sim), "ras_recovery_fsm", RAS_FSM_NORMAL,
        ras_edges, sizeof(ras_edges) / sizeof(ras_edges[0]));

    causim_vbus_t *bus = causim_sim_vbus(sim);
    (void)causim_vbus_register_mmio(bus, "RAS_BAR0", RAS_MMIO_BASE, RAS_MMIO_SIZE,
                                    ras_mmio_read, ras_mmio_write, &ctx);
    (void)causim_vbus_register_shm(bus, "ERR_RING", RAS_ERR_RING_BASE,
                                   RAS_ERR_RING_SLOTS * RAS_ERR_SLOT_STRIDE, false);

    causim_event_init(&ctx.fw_ev);
    causim_event_init(&ctx.host_irq_ev);
    causim_event_init(&ctx.dma_ev);
    causim_event_init(&ctx.npu0_ev);
    causim_event_init(&ctx.job_done_ev);

    (void)causim_virq_register(causim_sim_virq(sim), RAS_IRQ_VEC, host_ras_isr, &ctx);
    (void)causim_checker_add_invariant(causim_sim_checker(sim), "ras_safety", ras_invariants, &ctx);

    (void)causim_sim_spawn_daemon(sim, "ras_fw",   ctx.ag_ras_fw, ras_fw_fiber,    &ctx, 0U);
    (void)causim_sim_spawn_daemon(sim, "dma_eng0", ctx.ag_dma0,   dma_eng0_fiber,  &ctx, 0U);
    (void)causim_sim_spawn_daemon(sim, "npu_core0",ctx.ag_npu0,   npu_core0_fiber, &ctx, 0U);

    (void)causim_sim_spawn(sim, "hbm0_faults", ctx.ag_hbm0, hbm0_fault_injector_fiber, &ctx, 0U);
    (void)causim_sim_spawn(sim, "npu_core1",   ctx.ag_npu1, npu_core1_healthy_fiber,   &ctx, 0U);
    (void)causim_sim_spawn(sim, "host_kmd",    ctx.ag_host, host_kmd_fiber,            &ctx, 0U);

    if (mode == RAS_MODE_BUG3_CASCADE_RESET_FSM) {
        (void)causim_sim_spawn(sim, "cascade_reset", ctx.ag_host,
                               host_rogue_cascade_reset_fiber, &ctx, 0U);
    }

    causim_run_result_t res = causim_sim_run(sim);
    if (perfetto_json_path != NULL) {
        (void)causim_trace_export_perfetto(causim_sim_trace(sim), perfetto_json_path);
    }

    causim_sim_destroy(sim);
    return res;
}
