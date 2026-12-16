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
    DETBUS_TRACE_FAIL,
    DETBUS_TRACE_USER
} detbus_trace_kind_t;

typedef struct detbus_trace_event {
    uint64_t           ts_ns;
    uint64_t           step;
    detbus_agent_id_t   agent;
    detbus_fiber_id_t   fiber;
    detbus_trace_kind_t kind;
    uint64_t           addr;
    uint64_t           val;
    uint32_t           aux;
    char               label[48];
} detbus_trace_event_t;

void   detbus_trace_record(detbus_trace_t *tr, detbus_trace_kind_t kind,
                          detbus_agent_id_t agent, detbus_fiber_id_t fiber,
                          uint64_t addr, uint64_t val, uint32_t aux,
                          const char *label);

size_t detbus_trace_count(const detbus_trace_t *tr);
const detbus_trace_event_t *detbus_trace_get(const detbus_trace_t *tr, size_t idx);

/* Export recorded timeline to Chrome Trace / Perfetto JSON format (ui.perfetto.dev). */
int detbus_trace_export_perfetto(const detbus_trace_t *tr, const char *json_path);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_TRACE_H */
