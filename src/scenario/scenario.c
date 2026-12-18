#include "detbus/scenario.h"
#include "detbus/checker.h"
#include "detbus/trace.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Deterministic Fault Gate
 * ============================================================================ */

static void fault_gate_init_common(detbus_fault_gate_t *g, const char *name,
                                   detbus_fault_mode_t mode) {
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
    snprintf(g->name, sizeof(g->name), "%s", (name && name[0]) ? name : "fault");
    g->mode = mode;
}

void detbus_fault_gate_init_off(detbus_fault_gate_t *g, const char *name) {
    fault_gate_init_common(g, name, DETBUS_FAULT_OFF);
}

void detbus_fault_gate_init_prob(detbus_fault_gate_t *g, const char *name,
                                 uint32_t prob_ppm, uint64_t max_hits,
                                 uint64_t cooldown_calls) {
    fault_gate_init_common(g, name, DETBUS_FAULT_PROB_PPM);
    if (!g) {
        return;
    }
    g->prob_ppm = prob_ppm;
    g->max_hits = max_hits;
    g->cooldown_calls = cooldown_calls;
}

void detbus_fault_gate_init_oneshot(detbus_fault_gate_t *g, const char *name,
                                    uint64_t target_call, uint64_t burst_len) {
    fault_gate_init_common(g, name, DETBUS_FAULT_ONESHOT_AT);
    if (!g) {
        return;
    }
    g->target_call = target_call;
    g->burst_len = (burst_len == 0ULL) ? 1ULL : burst_len;
}

void detbus_fault_gate_init_periodic(detbus_fault_gate_t *g, const char *name,
                                     uint64_t period_n, uint64_t max_hits) {
    fault_gate_init_common(g, name, DETBUS_FAULT_EVERY_N);
    if (!g) {
        return;
    }
    g->period_n = (period_n == 0ULL) ? 1ULL : period_n;
    g->max_hits = max_hits;
}

void detbus_fault_gate_init_mask64(detbus_fault_gate_t *g, const char *name,
                                   uint64_t mask64) {
    fault_gate_init_common(g, name, DETBUS_FAULT_MASK64);
    if (!g) {
        return;
    }
    g->mask64 = mask64;
}

void detbus_fault_gate_reset(detbus_fault_gate_t *g) {
    if (!g) {
        return;
    }
    g->calls = 0ULL;
    g->hits = 0ULL;
    g->last_hit_call = 0ULL;
    g->fired_mask64 = 0ULL;
    g->has_hit = false;
}

bool detbus_fault_gate_should_fire(detbus_fault_gate_t *g, detbus_sim_t *sim) {
    if (!g) {
        return false;
    }
    uint64_t call_idx = g->calls++;

    if (g->mode == DETBUS_FAULT_OFF) {
        return false;
    }
    if (g->max_hits > 0ULL && g->hits >= g->max_hits) {
        return false;
    }
    if (g->has_hit && g->cooldown_calls > 0ULL &&
        (call_idx - g->last_hit_call) <= g->cooldown_calls) {
        return false;
    }

    bool fire = false;
    switch (g->mode) {
        case DETBUS_FAULT_PROB_PPM:
            if (sim) {
                fire = detbus_prng_chance_ppm(detbus_sim_prng(sim), g->prob_ppm);
            }
            break;
        case DETBUS_FAULT_ONESHOT_AT:
            fire = (call_idx >= g->target_call &&
                    call_idx < g->target_call + g->burst_len);
            break;
        case DETBUS_FAULT_EVERY_N:
            fire = (g->period_n > 0ULL) && (((call_idx + 1ULL) % g->period_n) == 0ULL);
            break;
        case DETBUS_FAULT_MASK64:
            if (call_idx < 64ULL) {
                fire = ((g->mask64 >> call_idx) & 1ULL) != 0ULL;
            }
            break;
        case DETBUS_FAULT_OFF:
        default:
            break;
    }

    if (fire) {
        g->hits++;
        g->last_hit_call = call_idx;
        if (call_idx < 64ULL) {
            g->fired_mask64 |= (1ULL << call_idx);
        }
        g->has_hit = true;
        if (sim) {
            detbus_agent_id_t ag = detbus_sim_current_agent(sim);
            detbus_trace_record(detbus_sim_trace(sim), DETBUS_TRACE_USER,
                                ag, detbus_sim_current_fiber(sim),
                                call_idx, g->hits, (uint32_t)g->mode, g->name);
            detbus_trace_counter(detbus_sim_trace(sim), ag, g->name, g->hits);
        }
    }
    return fire;
}

/* ============================================================================
 * Deterministic Weighted Scenario Engine
 * ============================================================================ */

void detbus_scenario_init(detbus_scenario_t *sc, detbus_sim_t *sim, const char *name) {
    if (!sc) {
        return;
    }
    memset(sc, 0, sizeof(*sc));
    sc->sim = sim;
    snprintf(sc->name, sizeof(sc->name), "%s", (name && name[0]) ? name : "scenario");
}

int detbus_scenario_add_action(detbus_scenario_t *sc,
                               const detbus_scenario_action_cfg_t *cfg) {
    if (!sc || !cfg || !cfg->run) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (sc->action_count >= DETBUS_SCENARIO_MAX_ACTIONS) {
        return DETBUS_ERR_LIMIT;
    }
    size_t id = sc->action_count++;
    detbus_scenario_action_t *a = &sc->actions[id];
    memset(a, 0, sizeof(*a));
    snprintf(a->name, sizeof(a->name), "%s",
             (cfg->name && cfg->name[0]) ? cfg->name : "action");
    a->weight = cfg->weight;
    a->cooldown_steps = cfg->cooldown_steps;
    a->is_fault = cfg->is_fault;
    a->can_run = cfg->can_run;
    a->run = cfg->run;
    a->ctx = cfg->ctx;
    return (int)id;
}

int detbus_scenario_attach_gate(detbus_scenario_t *sc, detbus_fault_gate_t *gate) {
    if (!sc || !gate) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (sc->gate_count >= DETBUS_SCENARIO_MAX_GATES) {
        return DETBUS_ERR_LIMIT;
    }
    sc->gates[sc->gate_count++] = gate;
    return DETBUS_OK;
}

void detbus_scenario_set_step_hook(detbus_scenario_t *sc,
                                   detbus_scenario_step_fn on_step, void *ctx) {
    if (!sc) {
        return;
    }
    sc->on_step = on_step;
    sc->on_step_ctx = ctx;
}

static detbus_status_t scenario_execute_action(detbus_scenario_t *sc, uint32_t action_id) {
    if (!sc || !sc->sim || action_id >= sc->action_count) {
        return DETBUS_ERR_INVALID_ARG;
    }
    detbus_sim_t *sim = sc->sim;
    if (detbus_sim_is_failed(sim)) {
        return detbus_sim_result(sim).status;
    }

    uint64_t step_idx = sc->total_steps_executed++;
    detbus_scenario_action_t *a = &sc->actions[action_id];
    a->exec_count++;
    a->last_step = step_idx;
    a->has_run = true;

    if (sc->history_count < DETBUS_SCENARIO_MAX_HISTORY) {
        detbus_scenario_record_t *rec = &sc->history[sc->history_count++];
        rec->step_idx = step_idx;
        rec->ts_ns = detbus_sim_now_ns(sim);
        rec->action_id = action_id;
    } else {
        sc->history_truncated = true;
    }

    detbus_trace_record(detbus_sim_trace(sim), DETBUS_TRACE_USER,
                        detbus_sim_current_agent(sim),
                        detbus_sim_current_fiber(sim),
                        step_idx, (uint64_t)action_id,
                        a->is_fault ? 1U : 0U, a->name);

    a->run(sim, step_idx, a->ctx);

    if (!detbus_sim_is_failed(sim) && sc->on_step) {
        sc->on_step(sim, step_idx, sc->on_step_ctx);
    }

    if (!detbus_sim_is_failed(sim)) {
        (void)detbus_checker_verify_all(detbus_sim_checker(sim));
    }

    return detbus_sim_is_failed(sim) ? detbus_sim_result(sim).status : DETBUS_OK;
}

int detbus_scenario_step_once(detbus_scenario_t *sc) {
    if (!sc || !sc->sim) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (detbus_sim_is_failed(sc->sim)) {
        return (int)detbus_sim_result(sc->sim).status;
    }

    uint64_t next_step = sc->total_steps_executed;
    uint32_t eligible_ids[DETBUS_SCENARIO_MAX_ACTIONS];
    uint32_t eligible_weights[DETBUS_SCENARIO_MAX_ACTIONS];
    size_t   eligible_count = 0U;
    uint64_t total_weight = 0ULL;

    for (size_t i = 0U; i < sc->action_count; ++i) {
        detbus_scenario_action_t *a = &sc->actions[i];
        if (a->weight == 0U) {
            continue;
        }
        if (a->has_run && a->cooldown_steps > 0U &&
            (next_step - a->last_step) <= (uint64_t)a->cooldown_steps) {
            continue;
        }
        if (a->can_run && !a->can_run(sc->sim, a->ctx)) {
            continue;
        }
        eligible_ids[eligible_count] = (uint32_t)i;
        eligible_weights[eligible_count] = a->weight;
        total_weight += (uint64_t)a->weight;
        eligible_count++;
    }

    if (eligible_count == 0U || total_weight == 0ULL) {
        return DETBUS_ERR_LIMIT;
    }

    uint64_t pick = detbus_prng_range(detbus_sim_prng(sc->sim), total_weight);
    uint64_t acc = 0ULL;
    uint32_t chosen = eligible_ids[eligible_count - 1U];
    for (size_t i = 0U; i < eligible_count; ++i) {
        acc += (uint64_t)eligible_weights[i];
        if (pick < acc) {
            chosen = eligible_ids[i];
            break;
        }
    }

    detbus_status_t st = scenario_execute_action(sc, chosen);
    if (st != DETBUS_OK) {
        return (int)st;
    }
    return (int)chosen;
}

detbus_status_t detbus_scenario_run(detbus_scenario_t *sc, uint64_t num_steps) {
    if (!sc || !sc->sim) {
        return DETBUS_ERR_INVALID_ARG;
    }
    for (uint64_t i = 0ULL; i < num_steps; ++i) {
        if (detbus_sim_is_failed(sc->sim)) {
            return detbus_sim_result(sc->sim).status;
        }
        int rc = detbus_scenario_step_once(sc);
        if (rc < 0) {
            if (rc == DETBUS_ERR_LIMIT && !detbus_sim_is_failed(sc->sim)) {
                /* No action eligible at this tick; still allow external clock step. */
                if (sc->on_step) {
                    sc->on_step(sc->sim, sc->total_steps_executed, sc->on_step_ctx);
                }
                if (!detbus_sim_is_failed(sc->sim)) {
                    (void)detbus_checker_verify_all(detbus_sim_checker(sc->sim));
                }
                continue;
            }
            return (detbus_status_t)rc;
        }
    }
    return detbus_sim_is_failed(sc->sim) ? detbus_sim_result(sc->sim).status : DETBUS_OK;
}

detbus_status_t detbus_scenario_run_script(detbus_scenario_t *sc,
                                           const uint32_t *action_ids,
                                           size_t count) {
    if (!sc || !sc->sim || (!action_ids && count > 0U)) {
        return DETBUS_ERR_INVALID_ARG;
    }
    for (size_t i = 0U; i < count; ++i) {
        detbus_status_t st = scenario_execute_action(sc, action_ids[i]);
        if (st != DETBUS_OK) {
            return st;
        }
    }
    return detbus_sim_is_failed(sc->sim) ? detbus_sim_result(sc->sim).status : DETBUS_OK;
}

detbus_status_t detbus_script_parse_csv(const char *csv,
                                        uint32_t *out_ids, size_t max_ids,
                                        size_t *out_count) {
    if (!csv || !out_ids || !out_count) {
        return DETBUS_ERR_INVALID_ARG;
    }
    size_t n = 0U;
    const char *p = csv;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '[' || *p == ']') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        if (!isdigit((unsigned char)*p)) {
            return DETBUS_ERR_INVALID_ARG;
        }
        unsigned long val = 0UL;
        while (isdigit((unsigned char)*p)) {
            unsigned long d = (unsigned long)(*p - '0');
            if (val > (0xFFFFFFFFUL - d) / 10UL) {
                return DETBUS_ERR_INVALID_ARG;
            }
            val = val * 10UL + d;
            ++p;
        }
        if (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t' && *p != ']') {
            return DETBUS_ERR_INVALID_ARG;
        }
        if (n >= max_ids) {
            return DETBUS_ERR_LIMIT;
        }
        out_ids[n++] = (uint32_t)val;
    }
    *out_count = n;
    return DETBUS_OK;
}

/* ============================================================================
 * Automated Delta-Debugging Shrinkers (Zeller ddmin + 1-minimal sweep)
 * ============================================================================ */

static bool shrink_budget_allows(size_t trials, size_t max_trials) {
    return (max_trials == 0U) || (trials < max_trials);
}

detbus_status_t detbus_shrink_action_script(const uint32_t *initial_script,
                                            size_t initial_len,
                                            detbus_script_fails_fn fails_fn,
                                            void *ctx,
                                            size_t max_trials,
                                            uint32_t *out_script,
                                            size_t *out_len,
                                            detbus_shrink_stats_t *out_stats) {
    if (!initial_script || initial_len == 0U || !fails_fn || !out_script || !out_len) {
        return DETBUS_ERR_INVALID_ARG;
    }

    uint32_t *cur = (uint32_t *)malloc(initial_len * sizeof(uint32_t));
    uint32_t *cand = (uint32_t *)malloc(initial_len * sizeof(uint32_t));
    if (!cur || !cand) {
        free(cur);
        free(cand);
        return DETBUS_ERR_NO_MEM;
    }

    memcpy(cur, initial_script, initial_len * sizeof(uint32_t));
    size_t cur_len = initial_len;
    size_t trials = 0U;

    /* Verify baseline fails */
    trials++;
    if (!fails_fn(cur, cur_len, ctx)) {
        free(cur);
        free(cand);
        return DETBUS_ERR_INVALID_ARG;
    }

    /* Try empty script first (edge case: failure does not require any action) */
    if (shrink_budget_allows(trials, max_trials)) {
        trials++;
        if (fails_fn(cand, 0U, ctx)) {
            cur_len = 0U;
        }
    }

    /* Zeller ddmin loop */
    size_t n = 2U;
    while (cur_len >= 2U && shrink_budget_allows(trials, max_trials)) {
        if (n > cur_len) {
            n = cur_len;
        }
        bool reduced = false;

        /* Phase 1: try subsets (keep only chunk i) — fastest drop when bug is localized */
        for (size_t i = 0U; i < n && shrink_budget_allows(trials, max_trials); ++i) {
            size_t start = (i * cur_len) / n;
            size_t end = ((i + 1U) * cur_len) / n;
            size_t clen = end - start;
            if (clen == 0U || clen >= cur_len) {
                continue;
            }
            memcpy(cand, cur + start, clen * sizeof(uint32_t));
            trials++;
            if (fails_fn(cand, clen, ctx)) {
                memcpy(cur, cand, clen * sizeof(uint32_t));
                cur_len = clen;
                n = 2U;
                reduced = true;
                break;
            }
        }
        if (reduced) {
            continue;
        }

        /* Phase 2: try complements (delete chunk i) */
        for (size_t i = 0U; i < n && shrink_budget_allows(trials, max_trials); ++i) {
            size_t start = (i * cur_len) / n;
            size_t end = ((i + 1U) * cur_len) / n;
            if (end <= start) {
                continue;
            }
            size_t prefix = start;
            size_t suffix = cur_len - end;
            size_t clen = prefix + suffix;
            if (clen == 0U || clen >= cur_len) {
                continue;
            }
            if (prefix > 0U) {
                memcpy(cand, cur, prefix * sizeof(uint32_t));
            }
            if (suffix > 0U) {
                memcpy(cand + prefix, cur + end, suffix * sizeof(uint32_t));
            }
            trials++;
            if (fails_fn(cand, clen, ctx)) {
                memcpy(cur, cand, clen * sizeof(uint32_t));
                cur_len = clen;
                n = (n > 2U) ? (n - 1U) : 2U;
                reduced = true;
                break;
            }
        }
        if (reduced) {
            continue;
        }

        if (n >= cur_len) {
            break;
        }
        n = (n * 2U < cur_len) ? (n * 2U) : cur_len;
    }

    if (cur_len > 0U) {
        memcpy(out_script, cur, cur_len * sizeof(uint32_t));
    }
    *out_len = cur_len;
    if (out_stats) {
        out_stats->initial_len = initial_len;
        out_stats->final_len = cur_len;
        out_stats->trials = trials;
    }

    free(cur);
    free(cand);
    return DETBUS_OK;
}

static size_t popcount_u64(uint64_t x) {
    size_t c = 0U;
    while (x != 0ULL) {
        x &= (x - 1ULL);
        c++;
    }
    return c;
}

detbus_status_t detbus_shrink_mask64(uint64_t initial_mask,
                                     detbus_mask64_fails_fn fails_fn,
                                     void *ctx,
                                     size_t max_trials,
                                     uint64_t *out_mask,
                                     detbus_shrink_stats_t *out_stats) {
    if (!fails_fn || !out_mask) {
        return DETBUS_ERR_INVALID_ARG;
    }

    size_t initial_bits = popcount_u64(initial_mask);
    size_t trials = 0U;

    trials++;
    if (!fails_fn(initial_mask, ctx)) {
        return DETBUS_ERR_INVALID_ARG;
    }

    uint64_t cur = initial_mask;

    /* Try zero faults first */
    if (cur != 0ULL && shrink_budget_allows(trials, max_trials)) {
        trials++;
        if (fails_fn(0ULL, ctx)) {
            cur = 0ULL;
        }
    }

    /* Extract active bit positions and apply ddmin over the set-bit array */
    uint32_t bits[64];
    size_t nbits = 0U;
    for (uint32_t b = 0U; b < 64U; ++b) {
        if (((cur >> b) & 1ULL) != 0ULL) {
            bits[nbits++] = b;
        }
    }

    size_t n = 2U;
    while (nbits >= 2U && shrink_budget_allows(trials, max_trials)) {
        if (n > nbits) {
            n = nbits;
        }
        bool reduced = false;

        /* Subset trials */
        for (size_t i = 0U; i < n && shrink_budget_allows(trials, max_trials); ++i) {
            size_t start = (i * nbits) / n;
            size_t end = ((i + 1U) * nbits) / n;
            if (end <= start || (end - start) >= nbits) {
                continue;
            }
            uint64_t cand = 0ULL;
            for (size_t k = start; k < end; ++k) {
                cand |= (1ULL << bits[k]);
            }
            trials++;
            if (fails_fn(cand, ctx)) {
                cur = cand;
                nbits = 0U;
                for (uint32_t b = 0U; b < 64U; ++b) {
                    if (((cur >> b) & 1ULL) != 0ULL) {
                        bits[nbits++] = b;
                    }
                }
                n = 2U;
                reduced = true;
                break;
            }
        }
        if (reduced) {
            continue;
        }

        /* Complement trials */
        for (size_t i = 0U; i < n && shrink_budget_allows(trials, max_trials); ++i) {
            size_t start = (i * nbits) / n;
            size_t end = ((i + 1U) * nbits) / n;
            if (end <= start) {
                continue;
            }
            uint64_t drop = 0ULL;
            for (size_t k = start; k < end; ++k) {
                drop |= (1ULL << bits[k]);
            }
            uint64_t cand = cur & ~drop;
            if (cand == cur) {
                continue;
            }
            trials++;
            if (fails_fn(cand, ctx)) {
                cur = cand;
                nbits = 0U;
                for (uint32_t b = 0U; b < 64U; ++b) {
                    if (((cur >> b) & 1ULL) != 0ULL) {
                        bits[nbits++] = b;
                    }
                }
                n = (n > 2U) ? (n - 1U) : 2U;
                reduced = true;
                break;
            }
        }
        if (reduced) {
            continue;
        }

        if (n >= nbits) {
            break;
        }
        n = (n * 2U < nbits) ? (n * 2U) : nbits;
    }

    *out_mask = cur;
    if (out_stats) {
        out_stats->initial_len = initial_bits;
        out_stats->final_len = popcount_u64(cur);
        out_stats->trials = trials;
    }
    return DETBUS_OK;
}

/* ============================================================================
 * Structured JSON Run / Failure Report
 * ============================================================================ */

static void write_json_str(FILE *fp, const char *s) {
    fputc('"', fp);
    if (s) {
        for (const char *p = s; *p; ++p) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', fp);
                fputc(*p, fp);
            } else if (*p == '\n') {
                fputs("\\n", fp);
            } else if (*p == '\r') {
                fputs("\\r", fp);
            } else if (*p == '\t') {
                fputs("\\t", fp);
            } else if ((unsigned char)*p >= 0x20U) {
                fputc(*p, fp);
            }
        }
    }
    fputc('"', fp);
}

int detbus_report_export_json(const detbus_sim_t *sim,
                              const detbus_scenario_t *sc,
                              const char *json_path) {
    if (!sim || !json_path || !json_path[0]) {
        return DETBUS_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(json_path, "w");
    if (!fp) {
        return DETBUS_ERR_IO;
    }

    detbus_run_result_t res = detbus_sim_result((detbus_sim_t *)sim);
    bool passed = (res.status == DETBUS_OK);

    fputs("{\n", fp);
    fputs("  \"schema\": \"detbus.report.v1\",\n", fp);
    fprintf(fp, "  \"seed\": %llu,\n", (unsigned long long)res.seed);
    fprintf(fp, "  \"passed\": %s,\n", passed ? "true" : "false");
    fprintf(fp, "  \"status\": \"%s\",\n", detbus_status_str(res.status));
    fputs("  \"reason\": ", fp);
    write_json_str(fp, res.reason[0] ? res.reason : (passed ? "PASS" : "FAILED"));
    fprintf(fp, ",\n  \"sim_steps\": %llu,\n", (unsigned long long)res.steps);
    fprintf(fp, "  \"now_ns\": %llu,\n", (unsigned long long)res.now_ns);

    /* Agent health table */
    size_t n_agents = detbus_sim_agent_count(sim);
    fputs("  \"agents\": [\n", fp);
    for (size_t a = 0U; a < n_agents; ++a) {
        fprintf(fp, "    {\"id\": %zu, \"name\": ", a);
        write_json_str(fp, detbus_sim_agent_name(sim, (detbus_agent_id_t)a));
        fputs(", \"domain\": ", fp);
        write_json_str(fp, detbus_sim_agent_domain(sim, (detbus_agent_id_t)a));
        fprintf(fp, ", \"health\": \"%s\"}%s\n",
                detbus_health_str(detbus_sim_get_agent_health(sim, (detbus_agent_id_t)a)),
                (a + 1U < n_agents) ? "," : "");
    }
    fputs("  ]", fp);

    if (sc) {
        fputs(",\n  \"scenario\": {\n", fp);
        fputs("    \"name\": ", fp);
        write_json_str(fp, sc->name);
        fprintf(fp, ",\n    \"executed_steps\": %llu,\n",
                (unsigned long long)sc->total_steps_executed);
        fprintf(fp, "    \"history_truncated\": %s,\n",
                sc->history_truncated ? "true" : "false");

        fputs("    \"actions\": [\n", fp);
        for (size_t i = 0U; i < sc->action_count; ++i) {
            const detbus_scenario_action_t *a = &sc->actions[i];
            fprintf(fp, "      {\"id\": %zu, \"name\": ", i);
            write_json_str(fp, a->name);
            fprintf(fp, ", \"weight\": %u, \"is_fault\": %s, \"count\": %llu}%s\n",
                    a->weight, a->is_fault ? "true" : "false",
                    (unsigned long long)a->exec_count,
                    (i + 1U < sc->action_count) ? "," : "");
        }
        fputs("    ],\n", fp);

        fputs("    \"fault_gates\": [\n", fp);
        for (size_t i = 0U; i < sc->gate_count; ++i) {
            const detbus_fault_gate_t *g = sc->gates[i];
            fputs("      {\"name\": ", fp);
            write_json_str(fp, g->name);
            fprintf(fp, ", \"calls\": %llu, \"hits\": %llu, \"fired_mask64\": \"0x%llx\"}%s\n",
                    (unsigned long long)g->calls,
                    (unsigned long long)g->hits,
                    (unsigned long long)g->fired_mask64,
                    (i + 1U < sc->gate_count) ? "," : "");
        }
        fputs("    ],\n", fp);

        fputs("    \"action_script\": [", fp);
        for (size_t i = 0U; i < sc->history_count; ++i) {
            fprintf(fp, "%s%u", (i > 0U) ? "," : "", sc->history[i].action_id);
        }
        fputs("],\n", fp);

        fputs("    \"history\": [\n", fp);
        for (size_t i = 0U; i < sc->history_count; ++i) {
            const detbus_scenario_record_t *r = &sc->history[i];
            const char *aname = (r->action_id < sc->action_count)
                                    ? sc->actions[r->action_id].name
                                    : "unknown";
            fprintf(fp, "      {\"step\": %llu, \"ts_ns\": %llu, \"action_id\": %u, \"action\": ",
                    (unsigned long long)r->step_idx,
                    (unsigned long long)r->ts_ns,
                    r->action_id);
            write_json_str(fp, aname);
            fprintf(fp, "}%s\n", (i + 1U < sc->history_count) ? "," : "");
        }
        fputs("    ]\n  }\n", fp);
    } else {
        fputc('\n', fp);
    }

    fputs("}\n", fp);

    if (fclose(fp) != 0) {
        return DETBUS_ERR_IO;
    }
    return DETBUS_OK;
}
