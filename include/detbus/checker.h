#ifndef DETBUS_CHECKER_H
#define DETBUS_CHECKER_H

#include "detbus/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns true if invariant holds; false triggers immediate simulation failure. */
typedef bool (*detbus_invariant_fn)(detbus_sim_t *sim, void *ctx,
                                   char *err_buf, size_t err_buf_sz);

int detbus_checker_add_invariant(detbus_checker_t *chk, const char *name,
                                detbus_invariant_fn fn, void *ctx);

/* Lightweight protocol FSM transition validator. */
typedef struct detbus_fsm_edge {
    uint32_t from_state;
    uint32_t to_state;
} detbus_fsm_edge_t;

int detbus_checker_register_fsm(detbus_checker_t *chk, const char *name,
                               uint32_t initial_state,
                               const detbus_fsm_edge_t *edges, size_t num_edges);

/* Record a state transition; fails simulation if (current -> next) is not whitelisted. */
bool detbus_checker_fsm_transition(detbus_checker_t *chk, int fsm_id, uint32_t next_state);
uint32_t detbus_checker_fsm_state(const detbus_checker_t *chk, int fsm_id);

/* Run all registered invariants (called automatically by scheduler after every step). */
bool detbus_checker_verify_all(detbus_checker_t *chk);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_CHECKER_H */
