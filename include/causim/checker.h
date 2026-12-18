#ifndef CAUSIM_CHECKER_H
#define CAUSIM_CHECKER_H

#include "causim/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns true if invariant holds; false triggers immediate simulation failure. */
typedef bool (*causim_invariant_fn)(causim_sim_t *sim, void *ctx,
                                   char *err_buf, size_t err_buf_sz);

int causim_checker_add_invariant(causim_checker_t *chk, const char *name,
                                causim_invariant_fn fn, void *ctx);

/* Lightweight protocol FSM transition validator. */
typedef struct causim_fsm_edge {
    uint32_t from_state;
    uint32_t to_state;
} causim_fsm_edge_t;

int causim_checker_register_fsm(causim_checker_t *chk, const char *name,
                               uint32_t initial_state,
                               const causim_fsm_edge_t *edges, size_t num_edges);

/* Record a state transition; fails simulation if (current -> next) is not whitelisted. */
bool causim_checker_fsm_transition(causim_checker_t *chk, int fsm_id, uint32_t next_state);
uint32_t causim_checker_fsm_state(const causim_checker_t *chk, int fsm_id);

/* Run all registered invariants (called automatically by scheduler after every step). */
bool causim_checker_verify_all(causim_checker_t *chk);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_CHECKER_H */
