#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *trace_kind_str(detbus_trace_kind_t k) {
    switch (k) {
        case DETBUS_TRACE_SCHED:       return "SCHED";
        case DETBUS_TRACE_MMIO_RD:     return "MMIO_RD";
        case DETBUS_TRACE_MMIO_WR:     return "MMIO_WR";
        case DETBUS_TRACE_SHM_RD:      return "SHM_RD";
        case DETBUS_TRACE_SHM_WR:      return "SHM_WR";
        case DETBUS_TRACE_SHM_DRAIN:   return "SHM_DRAIN";
        case DETBUS_TRACE_BARRIER_WMB: return "WMB";
        case DETBUS_TRACE_BARRIER_RMB: return "RMB";
        case DETBUS_TRACE_DMA_FLUSH:   return "DMA_FLUSH";
        case DETBUS_TRACE_DMA_INV:     return "DMA_INV";
        case DETBUS_TRACE_IRQ_RAISE:   return "IRQ_RAISE";
        case DETBUS_TRACE_IRQ_DELIVER: return "IRQ_DELIVER";
        case DETBUS_TRACE_IRQ_DROP:    return "IRQ_DROP";
        case DETBUS_TRACE_IRQ_STORM:   return "IRQ_STORM";
        case DETBUS_TRACE_FSM:         return "FSM";
        case DETBUS_TRACE_FAIL:        return "FAIL";
        case DETBUS_TRACE_USER:        return "USER";
        default:                      return "EVENT";
    }
}

static const char *agent_name(detbus_agent_id_t a) {
    switch (a) {
        case DETBUS_AGENT_HOST:   return "HOST";
        case DETBUS_AGENT_DEVICE: return "DEVICE";
        case DETBUS_AGENT_DMA:    return "DMA";
        case DETBUS_AGENT_IRQ:    return "IRQ";
        default:                 return "AGENT";
    }
}

int detbus_trace_init(detbus_trace_t *tr, detbus_sim_t *sim, bool enabled, uint32_t max_events) {
    memset(tr, 0, sizeof(*tr));
    tr->sim = sim;
    tr->enabled = enabled;
    if (!enabled) {
        return DETBUS_OK;
    }
    if (max_events == 0U) {
        max_events = 65536U;
    }
    tr->events = (detbus_trace_event_t *)calloc(max_events, sizeof(detbus_trace_event_t));
    if (!tr->events) {
        return DETBUS_ERR_NO_MEM;
    }
    tr->capacity = max_events;
    return DETBUS_OK;
}

void detbus_trace_deinit(detbus_trace_t *tr) {
    if (!tr) {
        return;
    }
    free(tr->events);
    tr->events = NULL;
    tr->capacity = 0U;
    tr->count = 0U;
}

void detbus_trace_record(detbus_trace_t *tr, detbus_trace_kind_t kind,
                        detbus_agent_id_t agent, detbus_fiber_id_t fiber,
                        uint64_t addr, uint64_t val, uint32_t aux,
                        const char *label) {
    if (!tr || !tr->enabled || !tr->events) {
        return;
    }
    /* Keep the most recent events if capacity is exceeded by overwriting last slot
     * only for non-FAIL, or always reserve the final slot for FAIL. */
    size_t idx = tr->count;
    if (idx >= tr->capacity) {
        if (kind == DETBUS_TRACE_FAIL && tr->capacity > 0U) {
            idx = tr->capacity - 1U;
        } else {
            return;
        }
    } else {
        tr->count++;
    }

    detbus_trace_event_t *e = &tr->events[idx];
    e->ts_ns = tr->sim->now_ns;
    e->step = tr->sim->steps;
    e->agent = agent;
    e->fiber = fiber;
    e->kind = kind;
    e->addr = addr;
    e->val = val;
    e->aux = aux;
    snprintf(e->label, sizeof(e->label), "%s", label ? label : "");
}

size_t detbus_trace_count(const detbus_trace_t *tr) {
    return tr ? tr->count : 0U;
}

const detbus_trace_event_t *detbus_trace_get(const detbus_trace_t *tr, size_t idx) {
    if (!tr || idx >= tr->count) {
        return NULL;
    }
    return &tr->events[idx];
}

static void write_escaped_json_str(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; *p; ++p) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', fp);
            fputc(*p, fp);
        } else if (*p == '\n') {
            fputs("\\n", fp);
        } else if ((unsigned char)*p >= 0x20U) {
            fputc(*p, fp);
        }
    }
    fputc('"', fp);
}

int detbus_trace_export_perfetto(const detbus_trace_t *tr, const char *json_path) {
    if (!tr || !json_path) {
        return DETBUS_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(json_path, "w");
    if (!fp) {
        return DETBUS_ERR_IO;
    }

    fputs("{\n  \"traceEvents\": [\n", fp);
    bool first = true;

    /* Metadata events: name each process (Agent) and thread (Fiber). */
    for (detbus_agent_id_t a = 0; a < DETBUS_MAX_AGENTS; ++a) {
        if (a > DETBUS_AGENT_IRQ) {
            continue;
        }
        if (!first) {
            fputs(",\n", fp);
        }
        first = false;
        fprintf(fp,
                "    {\"name\":\"process_name\",\"ph\":\"M\",\"pid\":%u,\"args\":{\"name\":\"%s\"}}",
                a + 1U, agent_name(a));
    }
    for (size_t i = 0; i < tr->sim->fiber_count; ++i) {
        const detbus_fiber_t *f = &tr->sim->fibers[i];
        if (!first) {
            fputs(",\n", fp);
        }
        first = false;
        fprintf(fp,
                "    {\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":%u,\"tid\":%u,\"args\":{\"name\":",
                f->agent + 1U, f->id + 1U);
        write_escaped_json_str(fp, f->name);
        fputs("}}", fp);
    }

    /* Timeline events: Chrome Trace uses microseconds, map 1 ns -> 0.001 us (preserve sub-us). */
    for (size_t i = 0; i < tr->count; ++i) {
        const detbus_trace_event_t *e = &tr->events[i];
        if (!first) {
            fputs(",\n", fp);
        }
        first = false;

        double ts_us = (double)e->ts_ns / 1000.0;
        const char *kstr = trace_kind_str(e->kind);

        fprintf(fp, "    {\"name\":");
        if (e->label[0] != '\0') {
            char name_buf[80];
            snprintf(name_buf, sizeof(name_buf), "%s:%s", kstr, e->label);
            write_escaped_json_str(fp, name_buf);
        } else {
            write_escaped_json_str(fp, kstr);
        }

        if (e->kind == DETBUS_TRACE_SCHED) {
            fprintf(fp,
                    ",\"cat\":\"sched\",\"ph\":\"X\",\"ts\":%.3f,\"dur\":0.005,"
                    "\"pid\":%u,\"tid\":%u,\"args\":{\"step\":%llu}}",
                    ts_us, e->agent + 1U, e->fiber + 1U,
                    (unsigned long long)e->step);
        } else {
            fprintf(fp,
                    ",\"cat\":\"%s\",\"ph\":\"i\",\"s\":\"t\",\"ts\":%.3f,"
                    "\"pid\":%u,\"tid\":%u,\"args\":{\"step\":%llu,\"addr\":\"0x%llx\","
                    "\"val\":\"0x%llx\",\"aux\":%u}}",
                    kstr, ts_us, e->agent + 1U, e->fiber + 1U,
                    (unsigned long long)e->step,
                    (unsigned long long)e->addr,
                    (unsigned long long)e->val,
                    e->aux);
        }
    }

    fputs("\n  ]\n}\n", fp);
    if (fclose(fp) != 0) {
        return DETBUS_ERR_IO;
    }
    return DETBUS_OK;
}
