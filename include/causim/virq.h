#ifndef CAUSIM_VIRQ_H
#define CAUSIM_VIRQ_H

#include "causim/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*causim_isr_fn)(causim_sim_t *sim, uint32_t vector, void *ctx);

/* External IRQ sink callback for simulator backends (e.g. native_sim hw_irq_ctrl_set_irq
 * or QEMU Co-Sim IRQ_ASSERT). When set, due IRQs are delivered immediately from virtual
 * timers without requiring the internal fiber IRQ dispatcher. */
typedef void (*causim_virq_sink_fn)(causim_sim_t *sim, uint32_t vector, void *ctx);

typedef struct causim_irq_fault_cfg {
    uint64_t delay_min_ns;
    uint64_t delay_max_ns;
    uint32_t drop_prob_ppm;    /* Probability [0..1000000] to drop a raised IRQ */
    uint32_t storm_prob_ppm;   /* Probability [0..1000000] to inject extra duplicate IRQs */
    uint32_t storm_max_burst;  /* Max extra duplicate IRQs when storm triggers */
    uint64_t storm_gap_ns;     /* Spacing between burst IRQs */
} causim_irq_fault_cfg_t;

static inline causim_irq_fault_cfg_t causim_irq_fault_default(void) {
    causim_irq_fault_cfg_t c;
    c.delay_min_ns = 10U;
    c.delay_max_ns = 200U;
    c.drop_prob_ppm = 0U;
    c.storm_prob_ppm = 0U;
    c.storm_max_burst = 3U;
    c.storm_gap_ns = 25U;
    return c;
}

typedef struct causim_irq_stats {
    uint64_t raised;
    uint64_t delivered;
    uint64_t dropped;
    uint64_t storm_injected;
} causim_irq_stats_t;

int  causim_virq_register(causim_virq_t *virq, uint32_t vector,
                         causim_isr_fn isr, void *ctx);
void causim_virq_set_external_sink(causim_virq_t *virq, causim_virq_sink_fn sink, void *ctx);
void causim_virq_set_fault_cfg(causim_virq_t *virq, const causim_irq_fault_cfg_t *cfg);
void causim_virq_mask(causim_virq_t *virq, uint32_t vector, bool masked);
void causim_virq_raise(causim_virq_t *virq, uint32_t vector);
void causim_virq_get_stats(const causim_virq_t *virq, causim_irq_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_VIRQ_H */
