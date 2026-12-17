#ifndef DETBUS_TRACE_H
#define DETBUS_TRACE_H

#include "detbus/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum detbus_trace_kind {
    DETBUS_TRACE_SCHED = 0,
    DETBUS_TRACE_MMIO_RD,
    DETBUS_TRACE_MMIO_WR,
    DETBUS_TRACE_SHM_RD,
    DETBUS_TRACE_SHM_WR,
    DETBUS_TRACE_SHM_DRAIN,
    DETBUS_TRACE_BARRIER_WMB,
    DETBUS_TRACE_BARRIER_RMB,
    DETBUS_TRACE_DMA_FLUSH,
    DETBUS_TRACE_DMA_INV,
    DETBUS_TRACE_IRQ_RAISE,
    DETBUS_TRACE_IRQ_DELIVER,
    DETBUS_TRACE_IRQ_DROP,
    DETBUS_TRACE_IRQ_STORM,
    DETBUS_TRACE_FSM,
    DETBUS_TRACE_FLOW_START,
    DETBUS_TRACE_FLOW_STEP,
    DETBUS_TRACE_FLOW_END,
    DETBUS_TRACE_COUNTER,
    DETBUS_TRACE_IP_HEALTH,
    DETBUS_TRACE_FAIL,
    DETBUS_TRACE_USER
} detbus_trace_kind_t;

typedef struct detbus_trace_event {
    uint64_t            ts_ns;
    uint64_t            step;
    detbus_agent_id_t   agent;
    detbus_fiber_id_t   fiber;
    detbus_trace_kind_t kind;
    uint64_t            addr;
    uint64_t            val;
    uint64_t            flow_id;
    uint32_t            aux;
    char                label[48];
} detbus_trace_event_t;

void   detbus_trace_record(detbus_trace_t *tr, detbus_trace_kind_t kind,
                           detbus_agent_id_t agent, detbus_fiber_id_t fiber,
                           uint64_t addr, uint64_t val, uint32_t aux,
                           const char *label);

void   detbus_trace_record_flow(detbus_trace_t *tr, detbus_trace_kind_t kind,
                                detbus_agent_id_t agent, detbus_fiber_id_t fiber,
                                uint64_t flow_id, uint64_t addr, uint64_t val,
                                uint32_t aux, const char *label);

/* Deterministic causal flow helpers (exported as Perfetto s/t/f arrows & RAS topology hops). */
uint64_t detbus_trace_next_flow_id(detbus_trace_t *tr);
void     detbus_trace_flow_start(detbus_trace_t *tr, uint64_t flow_id,
                                 detbus_agent_id_t agent, const char *label);
void     detbus_trace_flow_step(detbus_trace_t *tr, uint64_t flow_id,
                                detbus_agent_id_t agent, const char *label);
void     detbus_trace_flow_end(detbus_trace_t *tr, uint64_t flow_id,
                               detbus_agent_id_t agent, const char *label);

/* Counter metric (exported as Perfetto counter track 'C', e.g. CE count / queue depth). */
void     detbus_trace_counter(detbus_trace_t *tr, detbus_agent_id_t agent,
                              const char *name, uint64_t value);

size_t detbus_trace_count(const detbus_trace_t *tr);
const detbus_trace_event_t *detbus_trace_get(const detbus_trace_t *tr, size_t idx);

/* Export recorded timeline to Chrome Trace / Perfetto JSON format (ui.perfetto.dev)
 * with embedded detbusMeta for topology visualizers (tools/ras_viz.py). */
int detbus_trace_export_perfetto(const detbus_trace_t *tr, const char *json_path);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_TRACE_H */
