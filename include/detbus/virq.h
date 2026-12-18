#ifndef DETBUS_VIRQ_H
#define DETBUS_VIRQ_H

#include "detbus/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*detbus_isr_fn)(detbus_sim_t *sim, uint32_t vector, void *ctx);

/* External IRQ sink callback for simulator backends (e.g. native_sim hw_irq_ctrl_set_irq
 * or QEMU Co-Sim IRQ_ASSERT). When set, due IRQs are delivered immediately from virtual
 * timers without requiring the internal fiber IRQ dispatcher. */
typedef void (*detbus_virq_sink_fn)(detbus_sim_t *sim, uint32_t vector, void *ctx);

typedef struct detbus_irq_fault_cfg {
    uint64_t delay_min_ns;
    uint64_t delay_max_ns;
    uint32_t drop_prob_ppm;    /* Probability [0..1000000] to drop a raised IRQ */
    uint32_t storm_prob_ppm;   /* Probability [0..1000000] to inject extra duplicate IRQs */
    uint32_t storm_max_burst;  /* Max extra duplicate IRQs when storm triggers */
    uint64_t storm_gap_ns;     /* Spacing between burst IRQs */
} detbus_irq_fault_cfg_t;

static inline detbus_irq_fault_cfg_t detbus_irq_fault_default(void) {
    detbus_irq_fault_cfg_t c;
    c.delay_min_ns = 10U;
    c.delay_max_ns = 200U;
    c.drop_prob_ppm = 0U;
    c.storm_prob_ppm = 0U;
    c.storm_max_burst = 3U;
    c.storm_gap_ns = 25U;
    return c;
}

typedef struct detbus_irq_stats {
    uint64_t raised;
    uint64_t delivered;
    uint64_t dropped;
    uint64_t storm_injected;
} detbus_irq_stats_t;

int  detbus_virq_register(detbus_virq_t *virq, uint32_t vector,
                         detbus_isr_fn isr, void *ctx);
void detbus_virq_set_external_sink(detbus_virq_t *virq, detbus_virq_sink_fn sink, void *ctx);
void detbus_virq_set_fault_cfg(detbus_virq_t *virq, const detbus_irq_fault_cfg_t *cfg);
void detbus_virq_mask(detbus_virq_t *virq, uint32_t vector, bool masked);
void detbus_virq_raise(detbus_virq_t *virq, uint32_t vector);
void detbus_virq_get_stats(const detbus_virq_t *virq, detbus_irq_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_VIRQ_H */
