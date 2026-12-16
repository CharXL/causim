#include "internal.h"

#include <stdio.h>
#include <string.h>

void detbus_checker_init(detbus_checker_t *chk, detbus_sim_t *sim) {
    memset(chk, 0, sizeof(*chk));
    chk->sim = sim;
}

int detbus_checker_add_invariant(detbus_checker_t *chk, const char *name,
                                detbus_invariant_fn fn, void *ctx) {
    if (!chk || !fn) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (chk->inv_count >= DETBUS_MAX_INVARIANTS) {
        return DETBUS_ERR_LIMIT;
    }
    detbus_invariant_entry_t *e = &chk->invariants[chk->inv_count++];
    snprintf(e->name, sizeof(e->name), "%s", name ? name : "invariant");
    e->fn = fn;
    e->ctx = ctx;
    return DETBUS_OK;
}

int detbus_checker_register_fsm(detbus_checker_t *chk, const char *name,
                               uint32_t initial_state,
                               const detbus_fsm_edge_t *edges, size_t num_edges) {
    if (!chk || !edges || num_edges == 0U) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (chk->fsm_count >= DETBUS_MAX_FSMS || num_edges > DETBUS_MAX_FSM_EDGES) {
        return DETBUS_ERR_LIMIT;
    }
    int id = (int)chk->fsm_count++;
    detbus_fsm_entry_t *f = &chk->fsms[id];
    memset(f, 0, sizeof(*f));
    snprintf(f->name, sizeof(f->name), "%s", name ? name : "fsm");
    f->current_state = initial_state;
    memcpy(f->edges, edges, num_edges * sizeof(detbus_fsm_edge_t));
    f->num_edges = num_edges;
    return id;
}

bool detbus_checker_fsm_transition(detbus_checker_t *chk, int fsm_id, uint32_t next_state) {
    if (!chk || fsm_id < 0 || (size_t)fsm_id >= chk->fsm_count) {
        return false;
    }
    detbus_fsm_entry_t *f = &chk->fsms[fsm_id];
    uint32_t cur = f->current_state;

    bool allowed = false;
    for (size_t i = 0; i < f->num_edges; ++i) {
        if (f->edges[i].from_state == cur && f->edges[i].to_state == next_state) {
            allowed = true;
            break;
        }
    }

    detbus_trace_record(&chk->sim->trace, DETBUS_TRACE_FSM,
                       detbus_sim_current_agent(chk->sim), chk->sim->current_fiber,
                       cur, next_state, (uint32_t)fsm_id, f->name);

    if (!allowed) {
        detbus_sim_fail(chk->sim, DETBUS_ERR_FSM,
                       "Illegal FSM transition in '%s': %u -> %u",
                       f->name, cur, next_state);
        return false;
    }

    f->current_state = next_state;
    return true;
}

uint32_t detbus_checker_fsm_state(const detbus_checker_t *chk, int fsm_id) {
    if (!chk || fsm_id < 0 || (size_t)fsm_id >= chk->fsm_count) {
        return 0U;
    }
    return chk->fsms[fsm_id].current_state;
}

bool detbus_checker_verify_all(detbus_checker_t *chk) {
    if (!chk) {
        return true;
    }
    char err[192];
    for (size_t i = 0; i < chk->inv_count; ++i) {
        err[0] = '\0';
        if (!chk->invariants[i].fn(chk->sim, chk->invariants[i].ctx, err, sizeof(err))) {
            detbus_sim_fail(chk->sim, DETBUS_ERR_INVARIANT,
                           "Invariant '%s' failed: %s",
                           chk->invariants[i].name,
                           err[0] ? err : "unspecified");
            return false;
        }
    }
    return true;
}
