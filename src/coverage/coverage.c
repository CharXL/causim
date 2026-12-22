#include "causim/coverage.h"

#include <string.h>

static uint64_t g_edge_bits[CAUSIM_COV_MAP_WORDS];
static uint64_t g_state_bits[CAUSIM_COV_MAP_WORDS];

static uint32_t g_edge_list[CAUSIM_COV_MAX_EXPORT_IDS];
static uint32_t g_edge_list_len = 0U;

static uint64_t g_state_list[CAUSIM_COV_MAX_EXPORT_IDS];
static uint32_t g_state_list_len = 0U;

static uint32_t g_edges_hit = 0U;
static uint32_t g_states_hit = 0U;
static uint64_t g_total_edge_hits = 0ULL;
static uint64_t g_total_state_hits = 0ULL;
static uint32_t g_prev_loc = 0U;
static bool     g_cov_enabled = true;
static bool     g_compiler_active = false;

static uint64_t fnv1a_u64_words(const uint64_t *words, size_t n_words) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0U; i < n_words; ++i) {
        if (words[i] == 0ULL) {
            continue;
        }
        h ^= (uint64_t)i;
        h *= 1099511628211ULL;
        h ^= words[i];
        h *= 1099511628211ULL;
    }
    return h;
}

void causim_cov_reset(void) {
    memset(g_edge_bits, 0, sizeof(g_edge_bits));
    memset(g_state_bits, 0, sizeof(g_state_bits));
    g_edge_list_len = 0U;
    g_state_list_len = 0U;
    g_edges_hit = 0U;
    g_states_hit = 0U;
    g_total_edge_hits = 0ULL;
    g_total_state_hits = 0ULL;
    g_prev_loc = 0U;
}

void causim_cov_set_enabled(bool enabled) {
    g_cov_enabled = enabled;
}

void causim_cov_record_edge(uint32_t edge_id) {
    if (!g_cov_enabled) {
        return;
    }
    uint32_t idx = edge_id & (CAUSIM_COV_MAP_BITS - 1U);
    uint32_t word = idx >> 6U;
    uint64_t mask = 1ULL << (idx & 63U);
    g_total_edge_hits++;
    if ((g_edge_bits[word] & mask) == 0ULL) {
        g_edge_bits[word] |= mask;
        g_edges_hit++;
        if (g_edge_list_len < CAUSIM_COV_MAX_EXPORT_IDS) {
            g_edge_list[g_edge_list_len++] = idx;
        }
    }
}

void causim_cov_record_state(uint64_t state_hash) {
    if (!g_cov_enabled) {
        return;
    }
    uint64_t mixed = causim_cov_mix_u64(0x517cc1b727220a95ULL, state_hash);
    uint32_t idx = (uint32_t)(mixed & (CAUSIM_COV_MAP_BITS - 1U));
    uint32_t word = idx >> 6U;
    uint64_t mask = 1ULL << (idx & 63U);
    g_total_state_hits++;
    if ((g_state_bits[word] & mask) == 0ULL) {
        g_state_bits[word] |= mask;
        g_states_hit++;
        if (g_state_list_len < CAUSIM_COV_MAX_EXPORT_IDS) {
            g_state_list[g_state_list_len++] = state_hash;
        }
    }
}

void causim_cov_record_state_tag(const char *tag, uint64_t value) {
    uint64_t h = 14695981039346656037ULL;
    if (tag) {
        for (const unsigned char *p = (const unsigned char *)tag; *p; ++p) {
            h ^= (uint64_t)(*p);
            h *= 1099511628211ULL;
        }
    }
    causim_cov_record_state(causim_cov_mix_u64(h, value));
}

causim_cov_stats_t causim_cov_get_stats(void) {
    causim_cov_stats_t st;
    st.edges_hit = g_edges_hit;
    st.states_hit = g_states_hit;
    st.total_edge_hits = g_total_edge_hits;
    st.total_state_hits = g_total_state_hits;
    st.edge_bitmap_hash = fnv1a_u64_words(g_edge_bits, CAUSIM_COV_MAP_WORDS);
    st.state_bitmap_hash = fnv1a_u64_words(g_state_bits, CAUSIM_COV_MAP_WORDS);
    st.compiler_active = g_compiler_active;
    return st;
}

size_t causim_cov_copy_edge_ids(uint32_t *out, size_t max_out) {
    if (!out || max_out == 0U) {
        return 0U;
    }
    size_t n = ((size_t)g_edge_list_len < max_out) ? (size_t)g_edge_list_len : max_out;
    memcpy(out, g_edge_list, n * sizeof(uint32_t));
    return n;
}

size_t causim_cov_copy_state_hashes(uint64_t *out, size_t max_out) {
    if (!out || max_out == 0U) {
        return 0U;
    }
    size_t n = ((size_t)g_state_list_len < max_out) ? (size_t)g_state_list_len : max_out;
    memcpy(out, g_state_list, n * sizeof(uint64_t));
    return n;
}

void causim_cov_write_json(FILE *fp) {
    if (!fp || (g_edges_hit == 0U && g_states_hit == 0U)) {
        return;
    }
    causim_cov_stats_t st = causim_cov_get_stats();
    fputs(",\n  \"coverage\": {\n", fp);
    fprintf(fp, "    \"compiler_active\": %s,\n", st.compiler_active ? "true" : "false");
    fprintf(fp, "    \"edges_hit\": %u,\n", st.edges_hit);
    fprintf(fp, "    \"states_hit\": %u,\n", st.states_hit);
    fprintf(fp, "    \"total_edge_hits\": %llu,\n", (unsigned long long)st.total_edge_hits);
    fprintf(fp, "    \"total_state_hits\": %llu,\n", (unsigned long long)st.total_state_hits);
    fprintf(fp, "    \"edge_bitmap_hash\": \"0x%llx\",\n", (unsigned long long)st.edge_bitmap_hash);
    fprintf(fp, "    \"state_bitmap_hash\": \"0x%llx\",\n", (unsigned long long)st.state_bitmap_hash);

    fputs("    \"edge_ids\": [", fp);
    for (uint32_t i = 0U; i < g_edge_list_len; ++i) {
        fprintf(fp, "%s%u", (i > 0U) ? "," : "", g_edge_list[i]);
    }
    fputs("],\n", fp);

    fputs("    \"state_hashes\": [", fp);
    for (uint32_t i = 0U; i < g_state_list_len; ++i) {
        fprintf(fp, "%s\"0x%llx\"", (i > 0U) ? "," : "", (unsigned long long)g_state_list[i]);
    }
    fputs("]\n  }", fp);
}

/* ============================================================================
 * Compiler Instrumentation Hooks (GCC trace-pc & Clang trace-pc-guard)
 *
 * NOTE: This translation unit MUST be compiled WITHOUT -fsanitize-coverage=...
 * so the hooks never instrument themselves.
 * ============================================================================ */

#if defined(__GNUC__) || defined(__clang__)
#define CAUSIM_COV_WEAK __attribute__((weak))
#else
#define CAUSIM_COV_WEAK
#endif

CAUSIM_COV_WEAK void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop) {
    static uint32_t next_guard_id = 1U;
    if (!start || !stop || start == stop || *start != 0U) {
        return;
    }
    for (uint32_t *x = start; x < stop; ++x) {
        *x = next_guard_id++;
    }
    g_compiler_active = true;
}

CAUSIM_COV_WEAK void __sanitizer_cov_trace_pc_guard(uint32_t *guard) {
    if (!g_cov_enabled || !guard || *guard == 0U) {
        return;
    }
    g_compiler_active = true;
    uint32_t loc = (*guard) * 0x9e3779b1U;
    uint32_t edge = ((g_prev_loc >> 1U) ^ loc) & (CAUSIM_COV_MAP_BITS - 1U);
    g_prev_loc = loc;
    causim_cov_record_edge(edge);
}

#if defined(__GNUC__) || defined(__clang__)
CAUSIM_COV_WEAK void __sanitizer_cov_trace_pc(void) {
    if (!g_cov_enabled) {
        return;
    }
    g_compiler_active = true;
    uintptr_t pc = (uintptr_t)__builtin_return_address(0);
    /* Relative offset from this function makes edge IDs 100% PIE/ASLR-invariant
     * across separate isolated fuzzing processes of the same binary. */
    void (*self_fn)(void) = __sanitizer_cov_trace_pc;
    uintptr_t base_addr = 0U;
    memcpy(&base_addr, &self_fn, sizeof(base_addr));
    uintptr_t rel = pc - base_addr;
    uint32_t loc = (uint32_t)((rel ^ (rel >> 16U)) * 0x9e3779b1ULL);
    uint32_t edge = ((g_prev_loc >> 1U) ^ loc) & (CAUSIM_COV_MAP_BITS - 1U);
    g_prev_loc = loc;
    causim_cov_record_edge(edge);
}
#endif
