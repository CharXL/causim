#include "internal.h"

#include <stdio.h>
#include <string.h>

static void deliver_irq_now(causim_virq_t *virq, uint32_t vector, uint64_t flow_id) {
    causim_sim_t *sim = virq->sim;
    if (vector >= CAUSIM_MAX_IRQ_VECTORS) {
        return;
    }
    if (!virq->external_sink && !virq->vectors[vector].registered) {
        return;
    }
    if (virq->vectors[vector].masked) {
        virq->vectors[vector].pending_masked = true;
        virq->vectors[vector].masked_flow_id = flow_id;
        return;
    }

    virq->stats.delivered++;
    causim_trace_record_flow(&sim->trace, CAUSIM_TRACE_IRQ_DELIVER,
                             CAUSIM_AGENT_IRQ, sim->current_fiber,
                             flow_id, vector, virq->stats.delivered,
                             0U, "irq_deliver");
    if (flow_id != 0U) {
        char flabel[32];
        snprintf(flabel, sizeof(flabel), "irq_vec_%u", vector);
        causim_trace_flow_end(&sim->trace, flow_id, CAUSIM_AGENT_IRQ, flabel);
    }

    if (virq->external_sink) {
        virq->external_sink(sim, vector, virq->external_sink_ctx);
    }
    if (virq->vectors[vector].registered && virq->vectors[vector].isr) {
        virq->vectors[vector].isr(sim, vector, virq->vectors[vector].ctx);
    }
}

static void irq_enqueue(causim_virq_t *virq, uint32_t vector, uint64_t flow_id) {
    if (virq->external_sink) {
        deliver_irq_now(virq, vector, flow_id);
        return;
    }
    if (virq->q_count >= CAUSIM_MAX_IRQ_QUEUE) {
        return;
    }
    virq->queue[virq->q_tail].vector = vector;
    virq->queue[virq->q_tail].flow_id = flow_id;
    virq->q_tail = (virq->q_tail + 1U) % CAUSIM_MAX_IRQ_QUEUE;
    virq->q_count++;
    causim_sim_signal_event(virq->sim, &virq->q_ev);
}

static void virq_timer_cb(causim_sim_t *sim, void *arg) {
    causim_irq_pending_slot_t *slot = (causim_irq_pending_slot_t *)arg;
    uint32_t vector = slot->vector;
    uint64_t flow_id = slot->flow_id;
    slot->in_use = false;
    irq_enqueue(&sim->virq, vector, flow_id);
}

static int schedule_irq_delivery(causim_virq_t *virq, uint64_t delay_ns,
                                 uint32_t vector, uint64_t flow_id) {
    for (size_t i = 0; i < CAUSIM_MAX_TIMERS; ++i) {
        if (!virq->timer_slots[i].in_use) {
            virq->timer_slots[i].in_use = true;
            virq->timer_slots[i].vector = vector;
            virq->timer_slots[i].flow_id = flow_id;
            int rc = causim_sim_schedule_timer(virq->sim, delay_ns,
                                               virq_timer_cb, &virq->timer_slots[i]);
            if (rc != CAUSIM_OK) {
                virq->timer_slots[i].in_use = false;
            }
            return rc;
        }
    }
    return CAUSIM_ERR_LIMIT;
}

static void irq_dispatcher_fiber(causim_sim_t *sim, void *arg) {
    causim_virq_t *virq = (causim_virq_t *)arg;

    for (;;) {
        if (virq->q_count == 0U) {
            (void)causim_sim_wait_event(sim, &virq->q_ev, 0U);
            continue;
        }

        causim_irq_msg_t msg = virq->queue[virq->q_head];
        virq->q_head = (virq->q_head + 1U) % CAUSIM_MAX_IRQ_QUEUE;
        virq->q_count--;

        deliver_irq_now(virq, msg.vector, msg.flow_id);
        causim_sim_yield(sim);
    }
}

void causim_virq_init(causim_virq_t *virq, causim_sim_t *sim) {
    memset(virq, 0, sizeof(*virq));
    virq->sim = sim;
    virq->fault = causim_irq_fault_default();
    causim_event_init(&virq->q_ev);
}

void causim_virq_ensure_dispatcher(causim_virq_t *virq) {
    if (!virq || virq->dispatcher_spawned || virq->external_sink) {
        return;
    }
#ifdef CAUSIM_NO_FIBERS
    (void)irq_dispatcher_fiber;
    return;
#else
    bool any_registered = false;
    for (size_t i = 0; i < CAUSIM_MAX_IRQ_VECTORS; ++i) {
        if (virq->vectors[i].registered) {
            any_registered = true;
            break;
        }
    }
    if (any_registered) {
        virq->dispatcher_spawned = true;
        (void)causim_sim_spawn_daemon(virq->sim, "irq_dispatch", CAUSIM_AGENT_IRQ,
                                      irq_dispatcher_fiber, virq, 0U);
    }
#endif
}

void causim_virq_set_external_sink(causim_virq_t *virq, causim_virq_sink_fn sink, void *ctx) {
    if (!virq) {
        return;
    }
    virq->external_sink = sink;
    virq->external_sink_ctx = ctx;
}

int causim_virq_register(causim_virq_t *virq, uint32_t vector,
                         causim_isr_fn isr, void *ctx) {
    if (!virq || !isr || vector >= CAUSIM_MAX_IRQ_VECTORS) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    virq->vectors[vector].registered = true;
    virq->vectors[vector].masked = false;
    virq->vectors[vector].pending_masked = false;
    virq->vectors[vector].masked_flow_id = 0U;
    virq->vectors[vector].isr = isr;
    virq->vectors[vector].ctx = ctx;
    causim_virq_ensure_dispatcher(virq);
    return CAUSIM_OK;
}

void causim_virq_set_fault_cfg(causim_virq_t *virq, const causim_irq_fault_cfg_t *cfg) {
    if (!virq || !cfg) {
        return;
    }
    virq->fault = *cfg;
}

void causim_virq_mask(causim_virq_t *virq, uint32_t vector, bool masked) {
    if (!virq || vector >= CAUSIM_MAX_IRQ_VECTORS) {
        return;
    }
    virq->vectors[vector].masked = masked;
    if (!masked && virq->vectors[vector].pending_masked) {
        virq->vectors[vector].pending_masked = false;
        uint64_t fid = virq->vectors[vector].masked_flow_id;
        virq->vectors[vector].masked_flow_id = 0U;
        irq_enqueue(virq, vector, fid);
    }
}

void causim_virq_raise(causim_virq_t *virq, uint32_t vector) {
    if (!virq || vector >= CAUSIM_MAX_IRQ_VECTORS) {
        return;
    }
    causim_sim_t *sim = virq->sim;
    causim_agent_id_t src_agent = causim_sim_current_agent(sim);
    virq->stats.raised++;

    uint64_t flow_id = causim_trace_next_flow_id(&sim->trace);
    causim_trace_record_flow(&sim->trace, CAUSIM_TRACE_IRQ_RAISE,
                             src_agent, sim->current_fiber,
                             flow_id, vector, virq->stats.raised, 0U, "irq_raise");

    if (causim_prng_chance_ppm(&sim->prng, virq->fault.drop_prob_ppm)) {
        virq->stats.dropped++;
        causim_trace_record_flow(&sim->trace, CAUSIM_TRACE_IRQ_DROP,
                                 CAUSIM_AGENT_IRQ, sim->current_fiber,
                                 flow_id, vector, virq->stats.dropped, 0U, "irq_drop");
        causim_sim_chaos_point(sim, "irq_drop");
        return;
    }

    if (flow_id != 0U) {
        char flabel[32];
        snprintf(flabel, sizeof(flabel), "irq_vec_%u", vector);
        causim_trace_flow_start(&sim->trace, flow_id, src_agent, flabel);
    }

    uint64_t delay = virq->fault.delay_min_ns;
    if (virq->fault.delay_max_ns > virq->fault.delay_min_ns) {
        delay += causim_prng_range(&sim->prng,
                                   virq->fault.delay_max_ns - virq->fault.delay_min_ns + 1U);
    }

    (void)schedule_irq_delivery(virq, delay, vector, flow_id);

    if (virq->fault.storm_max_burst > 0U &&
        causim_prng_chance_ppm(&sim->prng, virq->fault.storm_prob_ppm)) {
        uint32_t burst = 1U + (uint32_t)causim_prng_range(&sim->prng,
                                                          virq->fault.storm_max_burst);
        uint64_t gap = virq->fault.storm_gap_ns > 0U ? virq->fault.storm_gap_ns : 10U;
        for (uint32_t k = 0; k < burst; ++k) {
            (void)schedule_irq_delivery(virq, delay + (uint64_t)(k + 1U) * gap, vector, 0U);
            virq->stats.storm_injected++;
        }
        causim_trace_record_flow(&sim->trace, CAUSIM_TRACE_IRQ_STORM,
                                 CAUSIM_AGENT_IRQ, sim->current_fiber,
                                 flow_id, vector, burst, 0U, "irq_storm");
    }

    causim_sim_chaos_point(sim, "irq_raise");
}

void causim_virq_get_stats(const causim_virq_t *virq, causim_irq_stats_t *out) {
    if (!virq || !out) {
        return;
    }
    *out = virq->stats;
}
