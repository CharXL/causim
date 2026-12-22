#ifndef CAUSIM_COVERAGE_H
#define CAUSIM_COVERAGE_H

#include "causim/types.h"

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Coverage & State-Space Feedback (v0.5)
 *
 * Lightweight zero-allocation coverage runtime supporting:
 *   1. Compiler edge coverage:
 *        - GCC:   -fsanitize-coverage=trace-pc      (ASLR-invariant rel-PC edges)
 *        - Clang: -fsanitize-coverage=trace-pc-guard (deterministic guard IDs)
 *   2. Explicit firmware state-space feedback (Antithesis-style semantic coverage):
 *        - causim_cov_record_state(hash) for FSM states, queue depths, modes, etc.
 *
 * Exported automatically in `causim.report.v1` JSON reports whenever any edge
 * or state hash has been recorded during the run.
 * ============================================================================ */

#define CAUSIM_COV_MAP_BITS       65536U
#define CAUSIM_COV_MAP_WORDS      (CAUSIM_COV_MAP_BITS / 64U)
#define CAUSIM_COV_MAX_EXPORT_IDS 4096U

typedef struct causim_cov_stats {
    uint32_t edges_hit;          /* Distinct edge bits set in this run */
    uint32_t states_hit;         /* Distinct state hashes recorded in this run */
    uint64_t total_edge_hits;    /* Total edge hook invocations */
    uint64_t total_state_hits;   /* Total state hash recordings */
    uint64_t edge_bitmap_hash;   /* FNV-1a digest of the edge bitmap */
    uint64_t state_bitmap_hash;  /* FNV-1a digest of the state bitmap */
    bool     compiler_active;    /* True if compiler trace-pc(-guard) hooks fired */
} causim_cov_stats_t;

/* Reset edge and state bitmaps for a new deterministic simulation run.
 * Automatically called inside causim_sim_create(). */
void causim_cov_reset(void);

/* Enable or disable recording (enabled by default). */
void causim_cov_set_enabled(bool enabled);

/* Manually record a code/transition edge ID (0..65535). */
void causim_cov_record_edge(uint32_t edge_id);

/* Record a 64-bit firmware FSM / subsystem state hash (semantic coverage). */
void causim_cov_record_state(uint64_t state_hash);

/* Convenience helper: mix an ASCII tag string and state value and record it. */
void causim_cov_record_state_tag(const char *tag, uint64_t value);

/* Deterministic 64-bit hash mixer for building composite firmware state hashes:
 *   uint64_t h = causim_cov_mix_u64(0ULL, fsm_state);
 *   h = causim_cov_mix_u64(h, queue_depth);
 *   causim_cov_record_state(h); */
static inline uint64_t causim_cov_mix_u64(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return h;
}

/* Snapshot current coverage statistics. */
causim_cov_stats_t causim_cov_get_stats(void);

/* Copy up to max_out distinct edge IDs / state hashes recorded in this run. */
size_t causim_cov_copy_edge_ids(uint32_t *out, size_t max_out);
size_t causim_cov_copy_state_hashes(uint64_t *out, size_t max_out);

/* Internal helper used by causim_report_export_json() to emit "coverage" JSON. */
void causim_cov_write_json(FILE *fp);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_COVERAGE_H */
