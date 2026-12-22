#include "causim/scenario.h"
#include "causim/checker.h"
#include "causim/coverage.h"
#include "causim/trace.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Deterministic Fault Gate
 * ============================================================================ */

static void fault_gate_init_common(causim_fault_gate_t *g, const char *name,
                                   causim_fault_mode_t mode) {
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
    snprintf(g->name, sizeof(g->name), "%s", (name && name[0]) ? name : "fault");
    g->mode = mode;
}

void causim_fault_gate_init_off(causim_fault_gate_t *g, const char *name) {
    fault_gate_init_common(g, name, CAUSIM_FAULT_OFF);
}

void causim_fault_gate_init_prob(causim_fault_gate_t *g, const char *name,
                                 uint32_t prob_ppm, uint64_t max_hits,
                                 uint64_t cooldown_calls) {
    fault_gate_init_common(g, name, CAUSIM_FAULT_PROB_PPM);
    if (!g) {
        return;
    }
    g->prob_ppm = prob_ppm;
    g->max_hits = max_hits;
    g->cooldown_calls = cooldown_calls;
}

void causim_fault_gate_init_oneshot(causim_fault_gate_t *g, const char *name,
                                    uint64_t target_call, uint64_t burst_len) {
    fault_gate_init_common(g, name, CAUSIM_FAULT_ONESHOT_AT);
    if (!g) {
        return;
    }
    g->target_call = target_call;
    g->burst_len = (burst_len == 0ULL) ? 1ULL : burst_len;
}

void causim_fault_gate_init_periodic(causim_fault_gate_t *g, const char *name,
                                     uint64_t period_n, uint64_t max_hits) {
    fault_gate_init_common(g, name, CAUSIM_FAULT_EVERY_N);
    if (!g) {
        return;
    }
    g->period_n = (period_n == 0ULL) ? 1ULL : period_n;
    g->max_hits = max_hits;
}

void causim_fault_gate_init_mask64(causim_fault_gate_t *g, const char *name,
                                   uint64_t mask64) {
    fault_gate_init_common(g, name, CAUSIM_FAULT_MASK64);
    if (!g) {
        return;
    }
    g->mask64 = mask64;
}

void causim_fault_gate_reset(causim_fault_gate_t *g) {
    if (!g) {
        return;
    }
    g->calls = 0ULL;
    g->hits = 0ULL;
    g->last_hit_call = 0ULL;
    g->fired_mask64 = 0ULL;
    g->has_hit = false;
}

bool causim_fault_gate_should_fire(causim_fault_gate_t *g, causim_sim_t *sim) {
    if (!g) {
        return false;
    }
    uint64_t call_idx = g->calls++;

    if (g->mode == CAUSIM_FAULT_OFF) {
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
        case CAUSIM_FAULT_PROB_PPM:
            if (sim) {
                fire = causim_prng_chance_ppm(causim_sim_prng(sim), g->prob_ppm);
            }
            break;
        case CAUSIM_FAULT_ONESHOT_AT:
            fire = (call_idx >= g->target_call &&
                    call_idx < g->target_call + g->burst_len);
            break;
        case CAUSIM_FAULT_EVERY_N:
            fire = (g->period_n > 0ULL) && (((call_idx + 1ULL) % g->period_n) == 0ULL);
            break;
        case CAUSIM_FAULT_MASK64:
            if (call_idx < 64ULL) {
                fire = ((g->mask64 >> call_idx) & 1ULL) != 0ULL;
            }
            break;
        case CAUSIM_FAULT_OFF:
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
            causim_agent_id_t ag = causim_sim_current_agent(sim);
            causim_trace_record(causim_sim_trace(sim), CAUSIM_TRACE_USER,
                                ag, causim_sim_current_fiber(sim),
                                call_idx, g->hits, (uint32_t)g->mode, g->name);
            causim_trace_counter(causim_sim_trace(sim), ag, g->name, g->hits);
        }
    }
    return fire;
}

/* ============================================================================
 * Deterministic Weighted Scenario Engine
 * ============================================================================ */

void causim_scenario_init(causim_scenario_t *sc, causim_sim_t *sim, const char *name) {
    if (!sc) {
        return;
    }
    memset(sc, 0, sizeof(*sc));
    sc->sim = sim;
    snprintf(sc->name, sizeof(sc->name), "%s", (name && name[0]) ? name : "scenario");
}

int causim_scenario_add_action(causim_scenario_t *sc,
                               const causim_scenario_action_cfg_t *cfg) {
    if (!sc || !cfg || !cfg->run) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (sc->action_count >= CAUSIM_SCENARIO_MAX_ACTIONS) {
        return CAUSIM_ERR_LIMIT;
    }
    size_t id = sc->action_count++;
    causim_scenario_action_t *a = &sc->actions[id];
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

int causim_scenario_attach_gate(causim_scenario_t *sc, causim_fault_gate_t *gate) {
    if (!sc || !gate) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (sc->gate_count >= CAUSIM_SCENARIO_MAX_GATES) {
        return CAUSIM_ERR_LIMIT;
    }
    sc->gates[sc->gate_count++] = gate;
    return CAUSIM_OK;
}

void causim_scenario_set_step_hook(causim_scenario_t *sc,
                                   causim_scenario_step_fn on_step, void *ctx) {
    if (!sc) {
        return;
    }
    sc->on_step = on_step;
    sc->on_step_ctx = ctx;
}

void causim_scenario_set_checkpoint_report(causim_scenario_t *sc, const char *json_path) {
    if (!sc) {
        return;
    }
    sc->checkpoint_report_path = (json_path && json_path[0]) ? json_path : NULL;
}

static causim_status_t scenario_execute_action(causim_scenario_t *sc, uint32_t action_id) {
    if (!sc || !sc->sim || action_id >= sc->action_count) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    causim_sim_t *sim = sc->sim;
    if (causim_sim_is_failed(sim)) {
        return causim_sim_result(sim).status;
    }

    uint64_t step_idx = sc->total_steps_executed++;
    causim_scenario_action_t *a = &sc->actions[action_id];
    a->exec_count++;
    a->last_step = step_idx;
    a->has_run = true;

    if (sc->history_count < CAUSIM_SCENARIO_MAX_HISTORY) {
        causim_scenario_record_t *rec = &sc->history[sc->history_count++];
        rec->step_idx = step_idx;
        rec->ts_ns = causim_sim_now_ns(sim);
        rec->action_id = action_id;
    } else {
        sc->history_truncated = true;
    }

    causim_trace_record(causim_sim_trace(sim), CAUSIM_TRACE_USER,
                        causim_sim_current_agent(sim),
                        causim_sim_current_fiber(sim),
                        step_idx, (uint64_t)action_id,
                        a->is_fault ? 1U : 0U, a->name);

    /* Flush action_script before invoking the action so ASan/UBSan/SIGSEGV aborts
     * mid-action still preserve the full repro script on disk for shrinking. */
    if (sc->checkpoint_report_path && sc->checkpoint_report_path[0]) {
        (void)causim_report_export_json(sim, sc, sc->checkpoint_report_path);
    }

    a->run(sim, step_idx, a->ctx);

    if (!causim_sim_is_failed(sim) && sc->on_step) {
        sc->on_step(sim, step_idx, sc->on_step_ctx);
    }

    if (!causim_sim_is_failed(sim)) {
        (void)causim_checker_verify_all(causim_sim_checker(sim));
    }

    return causim_sim_is_failed(sim) ? causim_sim_result(sim).status : CAUSIM_OK;
}

int causim_scenario_step_once(causim_scenario_t *sc) {
    if (!sc || !sc->sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (causim_sim_is_failed(sc->sim)) {
        return (int)causim_sim_result(sc->sim).status;
    }

    uint64_t next_step = sc->total_steps_executed;
    uint32_t eligible_ids[CAUSIM_SCENARIO_MAX_ACTIONS];
    uint32_t eligible_weights[CAUSIM_SCENARIO_MAX_ACTIONS];
    size_t   eligible_count = 0U;
    uint64_t total_weight = 0ULL;

    for (size_t i = 0U; i < sc->action_count; ++i) {
        causim_scenario_action_t *a = &sc->actions[i];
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
        return CAUSIM_ERR_LIMIT;
    }

    uint64_t pick = causim_prng_range(causim_sim_prng(sc->sim), total_weight);
    uint64_t acc = 0ULL;
    uint32_t chosen = eligible_ids[eligible_count - 1U];
    for (size_t i = 0U; i < eligible_count; ++i) {
        acc += (uint64_t)eligible_weights[i];
        if (pick < acc) {
            chosen = eligible_ids[i];
            break;
        }
    }

    causim_status_t st = scenario_execute_action(sc, chosen);
    if (st != CAUSIM_OK) {
        return (int)st;
    }
    return (int)chosen;
}

causim_status_t causim_scenario_run(causim_scenario_t *sc, uint64_t num_steps) {
    if (!sc || !sc->sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    uint64_t effective_steps = (sc->config_steps_override > 0ULL)
                                   ? sc->config_steps_override
                                   : num_steps;
    for (uint64_t i = 0ULL; i < effective_steps; ++i) {
        if (causim_sim_is_failed(sc->sim)) {
            return causim_sim_result(sc->sim).status;
        }
        int rc = causim_scenario_step_once(sc);
        if (rc < 0) {
            if (rc == CAUSIM_ERR_LIMIT && !causim_sim_is_failed(sc->sim)) {
                /* No action eligible at this tick; still allow external clock step. */
                if (sc->on_step) {
                    sc->on_step(sc->sim, sc->total_steps_executed, sc->on_step_ctx);
                }
                if (!causim_sim_is_failed(sc->sim)) {
                    (void)causim_checker_verify_all(causim_sim_checker(sc->sim));
                }
                continue;
            }
            return (causim_status_t)rc;
        }
    }
    return causim_sim_is_failed(sc->sim) ? causim_sim_result(sc->sim).status : CAUSIM_OK;
}

causim_status_t causim_scenario_run_script(causim_scenario_t *sc,
                                           const uint32_t *action_ids,
                                           size_t count) {
    if (!sc || !sc->sim || (!action_ids && count > 0U)) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    for (size_t i = 0U; i < count; ++i) {
        causim_status_t st = scenario_execute_action(sc, action_ids[i]);
        if (st != CAUSIM_OK) {
            return st;
        }
    }
    return causim_sim_is_failed(sc->sim) ? causim_sim_result(sc->sim).status : CAUSIM_OK;
}

causim_status_t causim_script_parse_csv(const char *csv,
                                        uint32_t *out_ids, size_t max_ids,
                                        size_t *out_count) {
    if (!csv || !out_ids || !out_count) {
        return CAUSIM_ERR_INVALID_ARG;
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
            return CAUSIM_ERR_INVALID_ARG;
        }
        unsigned long val = 0UL;
        while (isdigit((unsigned char)*p)) {
            unsigned long d = (unsigned long)(*p - '0');
            if (val > (0xFFFFFFFFUL - d) / 10UL) {
                return CAUSIM_ERR_INVALID_ARG;
            }
            val = val * 10UL + d;
            ++p;
        }
        if (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t' && *p != ']') {
            return CAUSIM_ERR_INVALID_ARG;
        }
        if (n >= max_ids) {
            return CAUSIM_ERR_LIMIT;
        }
        out_ids[n++] = (uint32_t)val;
    }
    *out_count = n;
    return CAUSIM_OK;
}

/* ============================================================================
 * Automated Delta-Debugging Shrinkers (Zeller ddmin + 1-minimal sweep)
 * ============================================================================ */

static bool shrink_budget_allows(size_t trials, size_t max_trials) {
    return (max_trials == 0U) || (trials < max_trials);
}

causim_status_t causim_shrink_action_script(const uint32_t *initial_script,
                                            size_t initial_len,
                                            causim_script_fails_fn fails_fn,
                                            void *ctx,
                                            size_t max_trials,
                                            uint32_t *out_script,
                                            size_t *out_len,
                                            causim_shrink_stats_t *out_stats) {
    if (!initial_script || initial_len == 0U || !fails_fn || !out_script || !out_len) {
        return CAUSIM_ERR_INVALID_ARG;
    }

    uint32_t *cur = (uint32_t *)malloc(initial_len * sizeof(uint32_t));
    uint32_t *cand = (uint32_t *)malloc(initial_len * sizeof(uint32_t));
    if (!cur || !cand) {
        free(cur);
        free(cand);
        return CAUSIM_ERR_NO_MEM;
    }

    memcpy(cur, initial_script, initial_len * sizeof(uint32_t));
    size_t cur_len = initial_len;
    size_t trials = 0U;

    /* Verify baseline fails */
    trials++;
    if (!fails_fn(cur, cur_len, ctx)) {
        free(cur);
        free(cand);
        return CAUSIM_ERR_INVALID_ARG;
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
    return CAUSIM_OK;
}

static size_t popcount_u64(uint64_t x) {
    size_t c = 0U;
    while (x != 0ULL) {
        x &= (x - 1ULL);
        c++;
    }
    return c;
}

causim_status_t causim_shrink_mask64(uint64_t initial_mask,
                                     causim_mask64_fails_fn fails_fn,
                                     void *ctx,
                                     size_t max_trials,
                                     uint64_t *out_mask,
                                     causim_shrink_stats_t *out_stats) {
    if (!fails_fn || !out_mask) {
        return CAUSIM_ERR_INVALID_ARG;
    }

    size_t initial_bits = popcount_u64(initial_mask);
    size_t trials = 0U;

    trials++;
    if (!fails_fn(initial_mask, ctx)) {
        return CAUSIM_ERR_INVALID_ARG;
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
    return CAUSIM_OK;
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

int causim_report_export_json(const causim_sim_t *sim,
                              const causim_scenario_t *sc,
                              const char *json_path) {
    if (!sim || !json_path || !json_path[0]) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(json_path, "w");
    if (!fp) {
        return CAUSIM_ERR_IO;
    }

    causim_run_result_t res = causim_sim_result((causim_sim_t *)sim);
    bool passed = (res.status == CAUSIM_OK);

    fputs("{\n", fp);
    fputs("  \"schema\": \"causim.report.v1\",\n", fp);
    fprintf(fp, "  \"seed\": %llu,\n", (unsigned long long)res.seed);
    fprintf(fp, "  \"passed\": %s,\n", passed ? "true" : "false");
    fprintf(fp, "  \"status\": \"%s\",\n", causim_status_str(res.status));
    fputs("  \"reason\": ", fp);
    write_json_str(fp, res.reason[0] ? res.reason : (passed ? "PASS" : "FAILED"));
    fprintf(fp, ",\n  \"sim_steps\": %llu,\n", (unsigned long long)res.steps);
    fprintf(fp, "  \"now_ns\": %llu,\n", (unsigned long long)res.now_ns);

    /* Agent health table */
    size_t n_agents = causim_sim_agent_count(sim);
    fputs("  \"agents\": [\n", fp);
    for (size_t a = 0U; a < n_agents; ++a) {
        fprintf(fp, "    {\"id\": %zu, \"name\": ", a);
        write_json_str(fp, causim_sim_agent_name(sim, (causim_agent_id_t)a));
        fputs(", \"domain\": ", fp);
        write_json_str(fp, causim_sim_agent_domain(sim, (causim_agent_id_t)a));
        fprintf(fp, ", \"health\": \"%s\"}%s\n",
                causim_health_str(causim_sim_get_agent_health(sim, (causim_agent_id_t)a)),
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
            const causim_scenario_action_t *a = &sc->actions[i];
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
            const causim_fault_gate_t *g = sc->gates[i];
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
            const causim_scenario_record_t *r = &sc->history[i];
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
        fputs("    ]\n  }", fp);
    }
    causim_cov_write_json(fp);
    fputs("\n}\n", fp);

    if (fclose(fp) != 0) {
        return CAUSIM_ERR_IO;
    }
    return CAUSIM_OK;
}

/* ============================================================================
 * Declarative JSON Scenario & Fault Profile Loader (pure ISO C11, 0 deps)
 * ============================================================================ */

typedef struct json_cursor {
    const char *p;
} json_cursor_t;

static void json_skip_ws(json_cursor_t *c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r') {
        c->p++;
    }
}

static bool json_parse_string(json_cursor_t *c, char *out, size_t out_sz) {
    json_skip_ws(c);
    if (*c->p != '"') {
        return false;
    }
    c->p++;
    size_t len = 0U;
    while (*c->p != '\0' && *c->p != '"') {
        char ch = *c->p++;
        if ((unsigned char)ch < 0x20U) {
            return false;
        }
        if (ch == '\\') {
            char esc = *c->p++;
            if (esc == '\0') {
                return false;
            }
            switch (esc) {
                case '"':  ch = '"';  break;
                case '\\': ch = '\\'; break;
                case '/':  ch = '/';  break;
                case 'b':  ch = '\b'; break;
                case 'f':  ch = '\f'; break;
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case 'u':
                    for (int k = 0; k < 4; ++k) {
                        if (!isxdigit((unsigned char)c->p[k])) {
                            return false;
                        }
                    }
                    c->p += 4;
                    ch = '?';
                    break;
                default:
                    return false;
            }
        }
        if (out && out_sz > 0U && len + 1U < out_sz) {
            out[len++] = ch;
        }
    }
    if (*c->p != '"') {
        return false;
    }
    c->p++;
    if (out && out_sz > 0U) {
        out[len] = '\0';
    }
    return true;
}

static bool json_parse_u64(json_cursor_t *c, uint64_t *out) {
    json_skip_ws(c);
    if (*c->p == '"') {
        char buf[64];
        if (!json_parse_string(c, buf, sizeof(buf)) || buf[0] == '\0') {
            return false;
        }
        char *endp = NULL;
        unsigned long long v = strtoull(buf, &endp, 0);
        if (!endp || *endp != '\0') {
            return false;
        }
        *out = (uint64_t)v;
        return true;
    }
    if (!isdigit((unsigned char)*c->p)) {
        return false;
    }
    uint64_t v = 0ULL;
    while (isdigit((unsigned char)*c->p)) {
        uint64_t d = (uint64_t)(*c->p - '0');
        if (v > (UINT64_MAX - d) / 10ULL) {
            return false;
        }
        v = v * 10ULL + d;
        c->p++;
    }
    *out = v;
    return true;
}

static bool json_parse_bool(json_cursor_t *c, bool *out) {
    json_skip_ws(c);
    if (strncmp(c->p, "true", 4U) == 0 &&
        !isalnum((unsigned char)c->p[4]) && c->p[4] != '_') {
        c->p += 4;
        *out = true;
        return true;
    }
    if (strncmp(c->p, "false", 5U) == 0 &&
        !isalnum((unsigned char)c->p[5]) && c->p[5] != '_') {
        c->p += 5;
        *out = false;
        return true;
    }
    return false;
}

static bool json_skip_value(json_cursor_t *c, int depth) {
    if (depth > 32) {
        return false;
    }
    json_skip_ws(c);
    char ch = *c->p;
    if (ch == '"') {
        return json_parse_string(c, NULL, 0U);
    }
    if (ch == '{') {
        c->p++;
        json_skip_ws(c);
        if (*c->p == '}') {
            c->p++;
            return true;
        }
        for (;;) {
            if (!json_parse_string(c, NULL, 0U)) {
                return false;
            }
            json_skip_ws(c);
            if (*c->p != ':') {
                return false;
            }
            c->p++;
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
            json_skip_ws(c);
            if (*c->p == ',') {
                c->p++;
                continue;
            }
            if (*c->p == '}') {
                c->p++;
                return true;
            }
            return false;
        }
    }
    if (ch == '[') {
        c->p++;
        json_skip_ws(c);
        if (*c->p == ']') {
            c->p++;
            return true;
        }
        for (;;) {
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
            json_skip_ws(c);
            if (*c->p == ',') {
                c->p++;
                continue;
            }
            if (*c->p == ']') {
                c->p++;
                return true;
            }
            return false;
        }
    }
    if (ch == '-' || isdigit((unsigned char)ch)) {
        if (*c->p == '-') {
            c->p++;
        }
        if (!isdigit((unsigned char)*c->p)) {
            return false;
        }
        while (isdigit((unsigned char)*c->p)) {
            c->p++;
        }
        if (*c->p == '.') {
            c->p++;
            if (!isdigit((unsigned char)*c->p)) {
                return false;
            }
            while (isdigit((unsigned char)*c->p)) {
                c->p++;
            }
        }
        if (*c->p == 'e' || *c->p == 'E') {
            c->p++;
            if (*c->p == '+' || *c->p == '-') {
                c->p++;
            }
            if (!isdigit((unsigned char)*c->p)) {
                return false;
            }
            while (isdigit((unsigned char)*c->p)) {
                c->p++;
            }
        }
        return true;
    }
    if (strncmp(c->p, "true", 4U) == 0) {
        c->p += 4;
        return true;
    }
    if (strncmp(c->p, "false", 5U) == 0) {
        c->p += 5;
        return true;
    }
    if (strncmp(c->p, "null", 4U) == 0) {
        c->p += 4;
        return true;
    }
    return false;
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool parse_fault_mode_str(const char *s, causim_fault_mode_t *out) {
    if (ascii_ieq(s, "OFF")) {
        *out = CAUSIM_FAULT_OFF;
        return true;
    }
    if (ascii_ieq(s, "PROB_PPM") || ascii_ieq(s, "PROB")) {
        *out = CAUSIM_FAULT_PROB_PPM;
        return true;
    }
    if (ascii_ieq(s, "ONESHOT_AT") || ascii_ieq(s, "ONESHOT")) {
        *out = CAUSIM_FAULT_ONESHOT_AT;
        return true;
    }
    if (ascii_ieq(s, "EVERY_N") || ascii_ieq(s, "PERIODIC")) {
        *out = CAUSIM_FAULT_EVERY_N;
        return true;
    }
    if (ascii_ieq(s, "MASK64")) {
        *out = CAUSIM_FAULT_MASK64;
        return true;
    }
    return false;
}

static causim_scenario_action_t *find_action_by_name(causim_scenario_t *sc, const char *name) {
    for (size_t i = 0U; i < sc->action_count; ++i) {
        if (strcmp(sc->actions[i].name, name) == 0) {
            return &sc->actions[i];
        }
    }
    return NULL;
}

static causim_fault_gate_t *find_gate_by_name(causim_scenario_t *sc, const char *name) {
    for (size_t i = 0U; i < sc->gate_count; ++i) {
        if (sc->gates[i] && strcmp(sc->gates[i]->name, name) == 0) {
            return sc->gates[i];
        }
    }
    return NULL;
}

static bool parse_actions_object(json_cursor_t *c, causim_scenario_t *sc) {
    json_skip_ws(c);
    if (*c->p != '{') {
        return false;
    }
    c->p++;
    json_skip_ws(c);
    if (*c->p == '}') {
        c->p++;
        return true;
    }
    for (;;) {
        char aname[64];
        if (!json_parse_string(c, aname, sizeof(aname))) {
            return false;
        }
        json_skip_ws(c);
        if (*c->p != ':') {
            return false;
        }
        c->p++;
        json_skip_ws(c);

        causim_scenario_action_t *act = find_action_by_name(sc, aname);
        if (isdigit((unsigned char)*c->p)) {
            uint64_t w = 0ULL;
            if (!json_parse_u64(c, &w) || w > UINT32_MAX) {
                return false;
            }
            if (act) {
                act->weight = (uint32_t)w;
            }
        } else if (*c->p == '{') {
            c->p++;
            json_skip_ws(c);
            if (*c->p != '}') {
                for (;;) {
                    char key[48];
                    if (!json_parse_string(c, key, sizeof(key))) {
                        return false;
                    }
                    json_skip_ws(c);
                    if (*c->p != ':') {
                        return false;
                    }
                    c->p++;
                    if (strcmp(key, "weight") == 0) {
                        uint64_t w = 0ULL;
                        if (!json_parse_u64(c, &w) || w > UINT32_MAX) {
                            return false;
                        }
                        if (act) {
                            act->weight = (uint32_t)w;
                        }
                    } else if (strcmp(key, "cooldown_steps") == 0) {
                        uint64_t cd = 0ULL;
                        if (!json_parse_u64(c, &cd) || cd > UINT32_MAX) {
                            return false;
                        }
                        if (act) {
                            act->cooldown_steps = (uint32_t)cd;
                        }
                    } else if (strcmp(key, "is_fault") == 0) {
                        bool f = false;
                        if (!json_parse_bool(c, &f)) {
                            return false;
                        }
                        if (act) {
                            act->is_fault = f;
                        }
                    } else {
                        if (!json_skip_value(c, 1)) {
                            return false;
                        }
                    }
                    json_skip_ws(c);
                    if (*c->p == ',') {
                        c->p++;
                        continue;
                    }
                    if (*c->p == '}') {
                        break;
                    }
                    return false;
                }
            }
            c->p++;
        } else {
            return false;
        }

        json_skip_ws(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            return true;
        }
        return false;
    }
}

static bool parse_gates_object(json_cursor_t *c, causim_scenario_t *sc) {
    json_skip_ws(c);
    if (*c->p != '{') {
        return false;
    }
    c->p++;
    json_skip_ws(c);
    if (*c->p == '}') {
        c->p++;
        return true;
    }
    for (;;) {
        char gname[64];
        if (!json_parse_string(c, gname, sizeof(gname))) {
            return false;
        }
        json_skip_ws(c);
        if (*c->p != ':') {
            return false;
        }
        c->p++;
        json_skip_ws(c);
        if (*c->p != '{') {
            return false;
        }
        c->p++;
        json_skip_ws(c);

        causim_fault_gate_t *gate = find_gate_by_name(sc, gname);
        if (gate) {
            causim_fault_gate_reset(gate);
        }

        if (*c->p != '}') {
            for (;;) {
                char key[48];
                if (!json_parse_string(c, key, sizeof(key))) {
                    return false;
                }
                json_skip_ws(c);
                if (*c->p != ':') {
                    return false;
                }
                c->p++;

                if (strcmp(key, "mode") == 0) {
                    char mstr[32];
                    causim_fault_mode_t m = CAUSIM_FAULT_OFF;
                    if (!json_parse_string(c, mstr, sizeof(mstr)) ||
                        !parse_fault_mode_str(mstr, &m)) {
                        return false;
                    }
                    if (gate) {
                        gate->mode = m;
                    }
                } else if (strcmp(key, "prob_ppm") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->prob_ppm = (v > 1000000ULL) ? 1000000U : (uint32_t)v;
                    }
                } else if (strcmp(key, "target_call") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->target_call = v;
                        if (gate->burst_len == 0ULL) {
                            gate->burst_len = 1ULL;
                        }
                    }
                } else if (strcmp(key, "burst_len") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->burst_len = (v == 0ULL) ? 1ULL : v;
                    }
                } else if (strcmp(key, "period_n") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->period_n = v;
                    }
                } else if (strcmp(key, "mask64") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->mask64 = v;
                    }
                } else if (strcmp(key, "max_hits") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->max_hits = v;
                    }
                } else if (strcmp(key, "cooldown_calls") == 0) {
                    uint64_t v = 0ULL;
                    if (!json_parse_u64(c, &v)) {
                        return false;
                    }
                    if (gate) {
                        gate->cooldown_calls = v;
                    }
                } else {
                    if (!json_skip_value(c, 1)) {
                        return false;
                    }
                }

                json_skip_ws(c);
                if (*c->p == ',') {
                    c->p++;
                    continue;
                }
                if (*c->p == '}') {
                    break;
                }
                return false;
            }
        }
        c->p++;

        json_skip_ws(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            return true;
        }
        return false;
    }
}

causim_status_t causim_scenario_apply_config_json(causim_scenario_t *sc,
                                                  const char *json_str) {
    if (!sc || !json_str) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    json_cursor_t cur;
    cur.p = json_str;
    json_skip_ws(&cur);
    if (*cur.p != '{') {
        return CAUSIM_ERR_INVALID_ARG;
    }
    cur.p++;
    json_skip_ws(&cur);
    if (*cur.p != '}') {
        for (;;) {
            char key[64];
            if (!json_parse_string(&cur, key, sizeof(key))) {
                return CAUSIM_ERR_INVALID_ARG;
            }
            json_skip_ws(&cur);
            if (*cur.p != ':') {
                return CAUSIM_ERR_INVALID_ARG;
            }
            cur.p++;

            if (strcmp(key, "steps") == 0) {
                uint64_t st = 0ULL;
                if (!json_parse_u64(&cur, &st)) {
                    return CAUSIM_ERR_INVALID_ARG;
                }
                sc->config_steps_override = st;
            } else if (strcmp(key, "actions") == 0) {
                if (!parse_actions_object(&cur, sc)) {
                    return CAUSIM_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "fault_gates") == 0) {
                if (!parse_gates_object(&cur, sc)) {
                    return CAUSIM_ERR_INVALID_ARG;
                }
            } else {
                if (!json_skip_value(&cur, 1)) {
                    return CAUSIM_ERR_INVALID_ARG;
                }
            }

            json_skip_ws(&cur);
            if (*cur.p == ',') {
                cur.p++;
                continue;
            }
            if (*cur.p == '}') {
                break;
            }
            return CAUSIM_ERR_INVALID_ARG;
        }
    }
    cur.p++;
    json_skip_ws(&cur);
    if (*cur.p != '\0') {
        return CAUSIM_ERR_INVALID_ARG;
    }
    return CAUSIM_OK;
}

causim_status_t causim_scenario_apply_config_file(causim_scenario_t *sc,
                                                  const char *json_path) {
    if (!sc || !json_path || !json_path[0]) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(json_path, "rb");
    if (!fp) {
        return CAUSIM_ERR_IO;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return CAUSIM_ERR_IO;
    }
    long fsz = ftell(fp);
    if (fsz < 0 || fsz > (1024L * 1024L)) {
        fclose(fp);
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return CAUSIM_ERR_IO;
    }
    size_t len = (size_t)fsz;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        return CAUSIM_ERR_NO_MEM;
    }
    size_t rd = (len > 0U) ? fread(buf, 1U, len, fp) : 0U;
    fclose(fp);
    if (rd != len) {
        free(buf);
        return CAUSIM_ERR_IO;
    }
    buf[len] = '\0';

    causim_status_t st = causim_scenario_apply_config_json(sc, buf);
    free(buf);
    return st;
}

uint64_t causim_scenario_effective_steps(const causim_scenario_t *sc,
                                         uint64_t default_steps) {
    if (!sc || sc->config_steps_override == 0ULL) {
        return default_steps;
    }
    return sc->config_steps_override;
}
