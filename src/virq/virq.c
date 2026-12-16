#include "internal.h"

#include <stdio.h>
#include <string.h>

static void irq_enqueue(detbus_virq_t *virq, uint32_t vector) {
    if (virq->q_count >= DETBUS_MAX_IRQ_QUEUE) {
        return;
    }
    virq->queue[virq->q_tail] = vector;
    virq->q_tail = (virq->q_tail + 1U) % DETBUS_MAX_IRQ_QUEUE;
    virq->q_count++;
    detbus_sim_signal_event(virq->sim, &virq->q_ev);
}

static void virq_timer_cb(detbus_sim_t *sim, void *arg) {
    uint32_t vector = (uint32_t)(uintptr_t)arg;
    irq_enqueue(&sim->virq, vector);
}

static void irq_dispatcher_fiber(detbus_sim_t *sim, void *arg) {
    detbus_virq_t *virq = (detbus_virq_t *)arg;

    for (;;) {
        if (virq->q_count == 0U) {
            (void)detbus_sim_wait_event(sim, &virq->q_ev, 0U);
            continue;
        }

        uint32_t vec = virq->queue[virq->q_head];
        virq->q_head = (virq->q_head + 1U) % DETBUS_MAX_IRQ_QUEUE;
        virq->q_count--;

        if (vec >= DETBUS_MAX_IRQ_VECTORS || !virq->vectors[vec].registered) {
            continue;
        }
        if (virq->vectors[vec].masked) {
            virq->vectors[vec].pending_masked = true;
            continue;
        }

        virq->stats.delivered++;
        detbus_trace_record(&sim->trace, DETBUS_TRACE_IRQ_DELIVER,
                           DETBUS_AGENT_IRQ, sim->current_fiber,
                           vec, virq->stats.delivered, 0U, "irq_deliver");

        virq->vectors[vec].isr(sim, vec, virq->vectors[vec].ctx);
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
        irq_enqueue(virq, vector);
    }
}

void detbus_virq_raise(detbus_virq_t *virq, uint32_t vector) {
    if (!virq || vector >= DETBUS_MAX_IRQ_VECTORS) {
        return;
    }
    detbus_sim_t *sim = virq->sim;
    virq->stats.raised++;

    detbus_trace_record(&sim->trace, DETBUS_TRACE_IRQ_RAISE,
                       detbus_sim_current_agent(sim), sim->current_fiber,
                       vector, virq->stats.raised, 0U, "irq_raise");

    if (detbus_prng_chance_ppm(&sim->prng, virq->fault.drop_prob_ppm)) {
        virq->stats.dropped++;
        detbus_trace_record(&sim->trace, DETBUS_TRACE_IRQ_DROP,
                           DETBUS_AGENT_IRQ, sim->current_fiber,
                           vector, virq->stats.dropped, 0U, "irq_drop");
        detbus_sim_chaos_point(sim, "irq_drop");
        return;
    }

    uint64_t delay = virq->fault.delay_min_ns;
    if (virq->fault.delay_max_ns > virq->fault.delay_min_ns) {
        delay += detbus_prng_range(&sim->prng,
                                  virq->fault.delay_max_ns - virq->fault.delay_min_ns + 1U);
    }

    (void)detbus_sim_schedule_timer(sim, delay, virq_timer_cb, (void *)(uintptr_t)vector);

    if (virq->fault.storm_max_burst > 0U &&
        detbus_prng_chance_ppm(&sim->prng, virq->fault.storm_prob_ppm)) {
        uint32_t burst = 1U + (uint32_t)detbus_prng_range(&sim->prng,
                                                         virq->fault.storm_max_burst);
        uint64_t gap = virq->fault.storm_gap_ns > 0U ? virq->fault.storm_gap_ns : 10U;
        for (uint32_t k = 0; k < burst; ++k) {
            (void)detbus_sim_schedule_timer(sim, delay + (uint64_t)(k + 1U) * gap,
                                           virq_timer_cb, (void *)(uintptr_t)vector);
            virq->stats.storm_injected++;
        }
        detbus_trace_record(&sim->trace, DETBUS_TRACE_IRQ_STORM,
                           DETBUS_AGENT_IRQ, sim->current_fiber,
                           vector, burst, 0U, "irq_storm");
    }

    detbus_sim_chaos_point(sim, "irq_raise");
}

void detbus_virq_get_stats(const detbus_virq_t *virq, detbus_irq_stats_t *out) {
    if (!virq || !out) {
        return;
    }
    *out = virq->stats;
}
