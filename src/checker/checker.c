#include "internal.h"

#include <stdio.h>
#include <string.h>

void causim_checker_init(causim_checker_t *chk, causim_sim_t *sim) {
    memset(chk, 0, sizeof(*chk));
    chk->sim = sim;
}

int causim_checker_add_invariant(causim_checker_t *chk, const char *name,
                                causim_invariant_fn fn, void *ctx) {
    if (!chk || !fn) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (chk->inv_count >= CAUSIM_MAX_INVARIANTS) {
        return CAUSIM_ERR_LIMIT;
    }
    causim_invariant_entry_t *e = &chk->invariants[chk->inv_count++];
    snprintf(e->name, sizeof(e->name), "%s", name ? name : "invariant");
    e->fn = fn;
    e->ctx = ctx;
    return CAUSIM_OK;
}

int causim_checker_register_fsm(causim_checker_t *chk, const char *name,
                               uint32_t initial_state,
                               const causim_fsm_edge_t *edges, size_t num_edges) {
    if (!chk || !edges || num_edges == 0U) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (chk->fsm_count >= CAUSIM_MAX_FSMS || num_edges > CAUSIM_MAX_FSM_EDGES) {
        return CAUSIM_ERR_LIMIT;
    }
    int id = (int)chk->fsm_count++;
    causim_fsm_entry_t *f = &chk->fsms[id];
    memset(f, 0, sizeof(*f));
    snprintf(f->name, sizeof(f->name), "%s", name ? name : "fsm");
    f->current_state = initial_state;
    memcpy(f->edges, edges, num_edges * sizeof(causim_fsm_edge_t));
    f->num_edges = num_edges;
    return id;
}

bool causim_checker_fsm_transition(causim_checker_t *chk, int fsm_id, uint32_t next_state) {
    if (!chk || fsm_id < 0 || (size_t)fsm_id >= chk->fsm_count) {
        return false;
    }
    causim_fsm_entry_t *f = &chk->fsms[fsm_id];
    uint32_t cur = f->current_state;

    bool allowed = false;
    for (size_t i = 0; i < f->num_edges; ++i) {
        if (f->edges[i].from_state == cur && f->edges[i].to_state == next_state) {
            allowed = true;
            break;
        }
    }

    causim_trace_record(&chk->sim->trace, CAUSIM_TRACE_FSM,
                       causim_sim_current_agent(chk->sim), chk->sim->current_fiber,
                       cur, next_state, (uint32_t)fsm_id, f->name);

    if (!allowed) {
        causim_sim_fail(chk->sim, CAUSIM_ERR_FSM,
                       "Illegal FSM transition in '%s': %u -> %u",
                       f->name, cur, next_state);
        return false;
    }

    f->current_state = next_state;
    return true;
}

uint32_t causim_checker_fsm_state(const causim_checker_t *chk, int fsm_id) {
    if (!chk || fsm_id < 0 || (size_t)fsm_id >= chk->fsm_count) {
        return 0U;
    }
    return chk->fsms[fsm_id].current_state;
}

bool causim_checker_verify_all(causim_checker_t *chk) {
    if (!chk) {
        return true;
    }
    char err[192];
    for (size_t i = 0; i < chk->inv_count; ++i) {
        err[0] = '\0';
        if (!chk->invariants[i].fn(chk->sim, chk->invariants[i].ctx, err, sizeof(err))) {
            causim_sim_fail(chk->sim, CAUSIM_ERR_INVARIANT,
                           "Invariant '%s' failed: %s",
                           chk->invariants[i].name,
                           err[0] ? err : "unspecified");
            return false;
        }
    }
    return true;
}
