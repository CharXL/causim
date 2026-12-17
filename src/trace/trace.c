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
        case DETBUS_TRACE_FLOW_START:  return "FLOW_START";
        case DETBUS_TRACE_FLOW_STEP:   return "FLOW_STEP";
        case DETBUS_TRACE_FLOW_END:    return "FLOW_END";
        case DETBUS_TRACE_COUNTER:     return "COUNTER";
        case DETBUS_TRACE_IP_HEALTH:   return "IP_HEALTH";
        case DETBUS_TRACE_FAIL:        return "FAIL";
        case DETBUS_TRACE_USER:        return "USER";
        default:                       return "EVENT";
    }
}

int detbus_trace_init(detbus_trace_t *tr, detbus_sim_t *sim, bool enabled, uint32_t max_events) {
    memset(tr, 0, sizeof(*tr));
    tr->sim = sim;
    tr->enabled = enabled;
    tr->next_flow_id = 1U;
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

void detbus_trace_record_flow(detbus_trace_t *tr, detbus_trace_kind_t kind,
                              detbus_agent_id_t agent, detbus_fiber_id_t fiber,
                              uint64_t flow_id, uint64_t addr, uint64_t val,
                              uint32_t aux, const char *label) {
    if (!tr || !tr->enabled || !tr->events) {
        return;
    }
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
    e->flow_id = flow_id;
    e->aux = aux;
    snprintf(e->label, sizeof(e->label), "%s", label ? label : "");
}

void detbus_trace_record(detbus_trace_t *tr, detbus_trace_kind_t kind,
                         detbus_agent_id_t agent, detbus_fiber_id_t fiber,
                         uint64_t addr, uint64_t val, uint32_t aux,
                         const char *label) {
    detbus_trace_record_flow(tr, kind, agent, fiber, 0U, addr, val, aux, label);
}

uint64_t detbus_trace_next_flow_id(detbus_trace_t *tr) {
    if (!tr || !tr->enabled) {
        return 0U;
    }
    return tr->next_flow_id++;
}

void detbus_trace_flow_start(detbus_trace_t *tr, uint64_t flow_id,
                             detbus_agent_id_t agent, const char *label) {
    if (!tr) {
        return;
    }
    detbus_trace_record_flow(tr, DETBUS_TRACE_FLOW_START, agent,
                             tr->sim->current_fiber, flow_id, 0U, 0U, 0U, label);
}

void detbus_trace_flow_step(detbus_trace_t *tr, uint64_t flow_id,
                            detbus_agent_id_t agent, const char *label) {
    if (!tr) {
        return;
    }
    detbus_trace_record_flow(tr, DETBUS_TRACE_FLOW_STEP, agent,
                             tr->sim->current_fiber, flow_id, 0U, 0U, 0U, label);
}

void detbus_trace_flow_end(detbus_trace_t *tr, uint64_t flow_id,
                           detbus_agent_id_t agent, const char *label) {
    if (!tr) {
        return;
    }
    detbus_trace_record_flow(tr, DETBUS_TRACE_FLOW_END, agent,
                             tr->sim->current_fiber, flow_id, 0U, 0U, 0U, label);
}

void detbus_trace_counter(detbus_trace_t *tr, detbus_agent_id_t agent,
                          const char *name, uint64_t value) {
    if (!tr) {
        return;
    }
    detbus_trace_record_flow(tr, DETBUS_TRACE_COUNTER, agent,
                             tr->sim->current_fiber, 0U, 0U, value, 0U, name);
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

    /* Metadata events: name every registered IP/Agent (pid) and Fiber (tid). */
    for (size_t a = 0; a < tr->sim->agent_count; ++a) {
        const detbus_agent_info_t *ai = &tr->sim->agents[a];
        if (!ai->active) {
            continue;
        }
        if (!first) {
            fputs(",\n", fp);
        }
        first = false;
        fprintf(fp,
                "    {\"name\":\"process_name\",\"ph\":\"M\",\"pid\":%zu,\"args\":{\"name\":",
                a + 1U);
        write_escaped_json_str(fp, ai->name);
        fputs(",\"domain\":", fp);
        write_escaped_json_str(fp, ai->domain);
        fputs("}}", fp);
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

    /* Timeline events: map 1 ns -> 0.001 us so Perfetto preserves nanosecond ordering. */
    for (size_t i = 0; i < tr->count; ++i) {
        const detbus_trace_event_t *e = &tr->events[i];
        if (!first) {
            fputs(",\n", fp);
        }
        first = false;

        double ts_us = (double)e->ts_ns / 1000.0;
        const char *kstr = trace_kind_str(e->kind);
        const char *aname = detbus_sim_agent_name(tr->sim, e->agent);

        if (e->kind == DETBUS_TRACE_SCHED) {
            fprintf(fp, "    {\"name\":");
            write_escaped_json_str(fp, e->label[0] ? e->label : "sched");
            fprintf(fp,
                    ",\"cat\":\"sched\",\"ph\":\"X\",\"ts\":%.3f,\"dur\":0.005,"
                    "\"pid\":%u,\"tid\":%u,\"args\":{\"step\":%llu,\"agent\":",
                    ts_us, e->agent + 1U, e->fiber + 1U,
                    (unsigned long long)e->step);
            write_escaped_json_str(fp, aname);
            fputs("}}", fp);
        } else if (e->kind == DETBUS_TRACE_FLOW_START ||
                   e->kind == DETBUS_TRACE_FLOW_STEP ||
                   e->kind == DETBUS_TRACE_FLOW_END) {
            const char *ph = (e->kind == DETBUS_TRACE_FLOW_START) ? "s" :
                             (e->kind == DETBUS_TRACE_FLOW_STEP)  ? "t" : "f";
            fprintf(fp, "    {\"name\":");
            write_escaped_json_str(fp, e->label[0] ? e->label : "flow");
            fprintf(fp,
                    ",\"cat\":\"flow\",\"ph\":\"%s\",%s\"id\":%llu,\"ts\":%.3f,"
                    "\"pid\":%u,\"tid\":%u,\"args\":{\"step\":%llu,\"agent\":",
                    ph,
                    (e->kind == DETBUS_TRACE_FLOW_END) ? "\"bp\":\"e\"," : "",
                    (unsigned long long)e->flow_id,
                    ts_us, e->agent + 1U, e->fiber + 1U,
                    (unsigned long long)e->step);
            write_escaped_json_str(fp, aname);
            fputs("}}", fp);
        } else if (e->kind == DETBUS_TRACE_COUNTER) {
            fprintf(fp, "    {\"name\":");
            write_escaped_json_str(fp, e->label[0] ? e->label : "counter");
            fprintf(fp,
                    ",\"cat\":\"counter\",\"ph\":\"C\",\"ts\":%.3f,\"pid\":%u,"
                    "\"args\":{\"value\":%llu,\"step\":%llu,\"agent\":",
                    ts_us, e->agent + 1U,
                    (unsigned long long)e->val,
                    (unsigned long long)e->step);
            write_escaped_json_str(fp, aname);
            fputs("}}", fp);
        } else if (e->kind == DETBUS_TRACE_IP_HEALTH) {
            const char *from_h = detbus_health_str((detbus_health_t)e->addr);
            const char *to_h = detbus_health_str((detbus_health_t)e->val);
            char hname[96];
            snprintf(hname, sizeof(hname), "HEALTH:%s->%s", from_h, to_h);
            fprintf(fp, "    {\"name\":");
            write_escaped_json_str(fp, hname);
            fprintf(fp,
                    ",\"cat\":\"IP_HEALTH\",\"ph\":\"i\",\"s\":\"p\",\"ts\":%.3f,"
                    "\"pid\":%u,\"tid\":%u,\"args\":{\"step\":%llu,\"agent\":",
                    ts_us, e->agent + 1U, e->fiber + 1U,
                    (unsigned long long)e->step);
            write_escaped_json_str(fp, aname);
            fprintf(fp, ",\"from\":\"%s\",\"to\":\"%s\",\"flow_id\":%llu,\"reason\":",
                    from_h, to_h, (unsigned long long)e->flow_id);
            write_escaped_json_str(fp, e->label);
            fputs("}}", fp);
        } else {
            fprintf(fp, "    {\"name\":");
            if (e->label[0] != '\0') {
                char name_buf[80];
                snprintf(name_buf, sizeof(name_buf), "%s:%s", kstr, e->label);
                write_escaped_json_str(fp, name_buf);
            } else {
                write_escaped_json_str(fp, kstr);
            }
            fprintf(fp,
                    ",\"cat\":\"%s\",\"ph\":\"i\",\"s\":\"t\",\"ts\":%.3f,"
                    "\"pid\":%u,\"tid\":%u,\"args\":{\"step\":%llu,\"agent\":",
                    kstr, ts_us, e->agent + 1U, e->fiber + 1U,
                    (unsigned long long)e->step);
            write_escaped_json_str(fp, aname);
            fprintf(fp, ",\"addr\":\"0x%llx\",\"val\":\"0x%llx\",\"flow_id\":%llu,\"aux\":%u}}",
                    (unsigned long long)e->addr,
                    (unsigned long long)e->val,
                    (unsigned long long)e->flow_id,
                    e->aux);
        }
    }

    /* Embed detbusMeta for topology replayers (ignored by Perfetto/Chrome Trace). */
    fputs("\n  ],\n  \"detbusMeta\": {\n", fp);
    fprintf(fp, "    \"seed\": %llu,\n", (unsigned long long)tr->sim->seed);
    fprintf(fp, "    \"status\": \"%s\",\n",
            detbus_status_str(tr->sim->failed ? tr->sim->fail_status : DETBUS_OK));
    fputs("    \"reason\": ", fp);
    write_escaped_json_str(fp, tr->sim->failed ? tr->sim->fail_reason : "PASS");
    fprintf(fp, ",\n    \"steps\": %llu,\n", (unsigned long long)tr->sim->steps);
    fprintf(fp, "    \"now_ns\": %llu,\n", (unsigned long long)tr->sim->now_ns);
    fputs("    \"agents\": [\n", fp);
    for (size_t a = 0; a < tr->sim->agent_count; ++a) {
        const detbus_agent_info_t *ai = &tr->sim->agents[a];
        fprintf(fp, "      {\"id\": %zu, \"name\": ", a);
        write_escaped_json_str(fp, ai->name);
        fputs(", \"domain\": ", fp);
        write_escaped_json_str(fp, ai->domain);
        fprintf(fp, ", \"final_health\": \"%s\"}%s\n",
                detbus_health_str(ai->health),
                (a + 1U < tr->sim->agent_count) ? "," : "");
    }
    fputs("    ]\n  }\n}\n", fp);

    if (fclose(fp) != 0) {
        return DETBUS_ERR_IO;
    }
    return DETBUS_OK;
}
