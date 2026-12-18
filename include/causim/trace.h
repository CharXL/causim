#ifndef CAUSIM_TRACE_H
#define CAUSIM_TRACE_H

#include "causim/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum causim_trace_kind {
    CAUSIM_TRACE_SCHED = 0,
    CAUSIM_TRACE_MMIO_RD,
    CAUSIM_TRACE_MMIO_WR,
    CAUSIM_TRACE_SHM_RD,
    CAUSIM_TRACE_SHM_WR,
    CAUSIM_TRACE_SHM_DRAIN,
    CAUSIM_TRACE_BARRIER_WMB,
    CAUSIM_TRACE_BARRIER_RMB,
    CAUSIM_TRACE_DMA_FLUSH,
    CAUSIM_TRACE_DMA_INV,
    CAUSIM_TRACE_IRQ_RAISE,
    CAUSIM_TRACE_IRQ_DELIVER,
    CAUSIM_TRACE_IRQ_DROP,
    CAUSIM_TRACE_IRQ_STORM,
    CAUSIM_TRACE_FSM,
    CAUSIM_TRACE_FLOW_START,
    CAUSIM_TRACE_FLOW_STEP,
    CAUSIM_TRACE_FLOW_END,
    CAUSIM_TRACE_COUNTER,
    CAUSIM_TRACE_IP_HEALTH,
    CAUSIM_TRACE_FAIL,
    CAUSIM_TRACE_USER
} causim_trace_kind_t;

typedef struct causim_trace_event {
    uint64_t            ts_ns;
    uint64_t            step;
    causim_agent_id_t   agent;
    causim_fiber_id_t   fiber;
    causim_trace_kind_t kind;
    uint64_t            addr;
    uint64_t            val;
    uint64_t            flow_id;
    uint32_t            aux;
    char                label[48];
} causim_trace_event_t;

void   causim_trace_record(causim_trace_t *tr, causim_trace_kind_t kind,
                           causim_agent_id_t agent, causim_fiber_id_t fiber,
                           uint64_t addr, uint64_t val, uint32_t aux,
                           const char *label);

void   causim_trace_record_flow(causim_trace_t *tr, causim_trace_kind_t kind,
                                causim_agent_id_t agent, causim_fiber_id_t fiber,
                                uint64_t flow_id, uint64_t addr, uint64_t val,
                                uint32_t aux, const char *label);

/* Deterministic causal flow helpers (exported as Perfetto s/t/f arrows & RAS topology hops). */
uint64_t causim_trace_next_flow_id(causim_trace_t *tr);
void     causim_trace_flow_start(causim_trace_t *tr, uint64_t flow_id,
                                 causim_agent_id_t agent, const char *label);
void     causim_trace_flow_step(causim_trace_t *tr, uint64_t flow_id,
                                causim_agent_id_t agent, const char *label);
void     causim_trace_flow_end(causim_trace_t *tr, uint64_t flow_id,
                               causim_agent_id_t agent, const char *label);

/* Counter metric (exported as Perfetto counter track 'C', e.g. CE count / queue depth). */
void     causim_trace_counter(causim_trace_t *tr, causim_agent_id_t agent,
                              const char *name, uint64_t value);

size_t causim_trace_count(const causim_trace_t *tr);
const causim_trace_event_t *causim_trace_get(const causim_trace_t *tr, size_t idx);

/* Export recorded timeline to Chrome Trace / Perfetto JSON format (ui.perfetto.dev)
 * with embedded causimMeta for topology visualizers (tools/ras_viz.py). */
int causim_trace_export_perfetto(const causim_trace_t *tr, const char *json_path);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_TRACE_H */
