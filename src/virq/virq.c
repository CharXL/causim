#include "internal.h"

#include <stdio.h>
#include <string.h>

static void irq_enqueue(detbus_virq_t *virq, uint32_t vector, uint64_t flow_id) {
    if (virq->q_count >= DETBUS_MAX_IRQ_QUEUE) {
        return;
    }
    virq->queue[virq->q_tail].vector = vector;
    virq->queue[virq->q_tail].flow_id = flow_id;
    virq->q_tail = (virq->q_tail + 1U) % DETBUS_MAX_IRQ_QUEUE;
    virq->q_count++;
    detbus_sim_signal_event(virq->sim, &virq->q_ev);
}

static void virq_timer_cb(detbus_sim_t *sim, void *arg) {
    detbus_irq_pending_slot_t *slot = (detbus_irq_pending_slot_t *)arg;
    uint32_t vector = slot->vector;
    uint64_t flow_id = slot->flow_id;
    slot->in_use = false;
    irq_enqueue(&sim->virq, vector, flow_id);
}

static int schedule_irq_delivery(detbus_virq_t *virq, uint64_t delay_ns,
                                 uint32_t vector, uint64_t flow_id) {
    for (size_t i = 0; i < DETBUS_MAX_TIMERS; ++i) {
        if (!virq->timer_slots[i].in_use) {
            virq->timer_slots[i].in_use = true;
            virq->timer_slots[i].vector = vector;
            virq->timer_slots[i].flow_id = flow_id;
            int rc = detbus_sim_schedule_timer(virq->sim, delay_ns,
                                               virq_timer_cb, &virq->timer_slots[i]);
            if (rc != DETBUS_OK) {
                virq->timer_slots[i].in_use = false;
            }
            return rc;
        }
    }
    return DETBUS_ERR_LIMIT;
}

static void irq_dispatcher_fiber(detbus_sim_t *sim, void *arg) {
    detbus_virq_t *virq = (detbus_virq_t *)arg;

    for (;;) {
        if (virq->q_count == 0U) {
            (void)detbus_sim_wait_event(sim, &virq->q_ev, 0U);
            continue;
        }

        detbus_irq_msg_t msg = virq->queue[virq->q_head];
        virq->q_head = (virq->q_head + 1U) % DETBUS_MAX_IRQ_QUEUE;
        virq->q_count--;

        if (msg.vector >= DETBUS_MAX_IRQ_VECTORS || !virq->vectors[msg.vector].registered) {
            continue;
        }
        if (virq->vectors[msg.vector].masked) {
            virq->vectors[msg.vector].pending_masked = true;
            virq->vectors[msg.vector].masked_flow_id = msg.flow_id;
            continue;
        }

        virq->stats.delivered++;
        detbus_trace_record_flow(&sim->trace, DETBUS_TRACE_IRQ_DELIVER,
                                 DETBUS_AGENT_IRQ, sim->current_fiber,
                                 msg.flow_id, msg.vector, virq->stats.delivered,
                                 0U, "irq_deliver");
        if (msg.flow_id != 0U) {
            char flabel[32];
            snprintf(flabel, sizeof(flabel), "irq_vec_%u", msg.vector);
            detbus_trace_flow_end(&sim->trace, msg.flow_id, DETBUS_AGENT_IRQ, flabel);
        }

        virq->vectors[msg.vector].isr(sim, msg.vector, virq->vectors[msg.vector].ctx);
        detbus_sim_yield(sim);
    }
}

void detbus_virq_init(detbus_virq_t *virq, detbus_sim_t *sim) {
    memset(virq, 0, sizeof(*virq));
    virq->sim = sim;
    virq->fault = detbus_irq_fault_default();
    detbus_event_init(&virq->q_ev);
}

void detbus_virq_ensure_dispatcher(detbus_virq_t *virq) {
    if (!virq || virq->dispatcher_spawned) {
        return;
    }
    bool any_registered = false;
    for (size_t i = 0; i < DETBUS_MAX_IRQ_VECTORS; ++i) {
        if (virq->vectors[i].registered) {
            any_registered = true;
            break;
        }
    }
    if (any_registered) {
        virq->dispatcher_spawned = true;
        (void)detbus_sim_spawn_daemon(virq->sim, "irq_dispatch", DETBUS_AGENT_IRQ,
                                      irq_dispatcher_fiber, virq, 0U);
    }
}

int detbus_virq_register(detbus_virq_t *virq, uint32_t vector,
                         detbus_isr_fn isr, void *ctx) {
    if (!virq || !isr || vector >= DETBUS_MAX_IRQ_VECTORS) {
        return DETBUS_ERR_INVALID_ARG;
    }
    virq->vectors[vector].registered = true;
    virq->vectors[vector].masked = false;
    virq->vectors[vector].pending_masked = false;
    virq->vectors[vector].masked_flow_id = 0U;
    virq->vectors[vector].isr = isr;
    virq->vectors[vector].ctx = ctx;
    return DETBUS_OK;
}

void detbus_virq_set_fault_cfg(detbus_virq_t *virq, const detbus_irq_fault_cfg_t *cfg) {
    if (!virq || !cfg) {
        return;
    }
    virq->fault = *cfg;
}

void detbus_virq_mask(detbus_virq_t *virq, uint32_t vector, bool masked) {
    if (!virq || vector >= DETBUS_MAX_IRQ_VECTORS) {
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

void detbus_virq_raise(detbus_virq_t *virq, uint32_t vector) {
    if (!virq || vector >= DETBUS_MAX_IRQ_VECTORS) {
        return;
    }
    detbus_sim_t *sim = virq->sim;
    detbus_agent_id_t src_agent = detbus_sim_current_agent(sim);
    virq->stats.raised++;

    uint64_t flow_id = detbus_trace_next_flow_id(&sim->trace);
    detbus_trace_record_flow(&sim->trace, DETBUS_TRACE_IRQ_RAISE,
                             src_agent, sim->current_fiber,
                             flow_id, vector, virq->stats.raised, 0U, "irq_raise");

    if (detbus_prng_chance_ppm(&sim->prng, virq->fault.drop_prob_ppm)) {
        virq->stats.dropped++;
        detbus_trace_record_flow(&sim->trace, DETBUS_TRACE_IRQ_DROP,
                                 DETBUS_AGENT_IRQ, sim->current_fiber,
                                 flow_id, vector, virq->stats.dropped, 0U, "irq_drop");
        detbus_sim_chaos_point(sim, "irq_drop");
        return;
    }

    if (flow_id != 0U) {
        char flabel[32];
        snprintf(flabel, sizeof(flabel), "irq_vec_%u", vector);
        detbus_trace_flow_start(&sim->trace, flow_id, src_agent, flabel);
    }

    uint64_t delay = virq->fault.delay_min_ns;
    if (virq->fault.delay_max_ns > virq->fault.delay_min_ns) {
        delay += detbus_prng_range(&sim->prng,
                                   virq->fault.delay_max_ns - virq->fault.delay_min_ns + 1U);
    }

    (void)schedule_irq_delivery(virq, delay, vector, flow_id);

    if (virq->fault.storm_max_burst > 0U &&
        detbus_prng_chance_ppm(&sim->prng, virq->fault.storm_prob_ppm)) {
        uint32_t burst = 1U + (uint32_t)detbus_prng_range(&sim->prng,
                                                          virq->fault.storm_max_burst);
        uint64_t gap = virq->fault.storm_gap_ns > 0U ? virq->fault.storm_gap_ns : 10U;
        for (uint32_t k = 0; k < burst; ++k) {
            (void)schedule_irq_delivery(virq, delay + (uint64_t)(k + 1U) * gap, vector, 0U);
            virq->stats.storm_injected++;
        }
        detbus_trace_record_flow(&sim->trace, DETBUS_TRACE_IRQ_STORM,
                                 DETBUS_AGENT_IRQ, sim->current_fiber,
                                 flow_id, vector, burst, 0U, "irq_storm");
    }

    detbus_sim_chaos_point(sim, "irq_raise");
}

void detbus_virq_get_stats(const detbus_virq_t *virq, detbus_irq_stats_t *out) {
    if (!virq || !out) {
        return;
    }
    *out = virq->stats;
}
