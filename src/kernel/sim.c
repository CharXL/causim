#include "internal.h"
#include "causim/coverage.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *causim_status_str(causim_status_t st) {
    switch (st) {
        case CAUSIM_OK:                 return "OK";
        case CAUSIM_ERR_INVALID_ARG:    return "INVALID_ARG";
        case CAUSIM_ERR_NO_MEM:         return "NO_MEM";
        case CAUSIM_ERR_LIMIT:          return "LIMIT";
        case CAUSIM_ERR_DEADLOCK:       return "DEADLOCK";
        case CAUSIM_ERR_LIVELOCK:       return "LIVELOCK";
        case CAUSIM_ERR_INVARIANT:      return "INVARIANT_VIOLATION";
        case CAUSIM_ERR_FSM:            return "FSM_VIOLATION";
        case CAUSIM_ERR_CACHE_CONFLICT: return "CACHE_CONFLICT";
        case CAUSIM_ERR_IO:             return "IO_ERROR";
        case CAUSIM_ERR_BOUNDS:         return "BOUNDS_ERROR";
        default:                        return "UNKNOWN";
    }
}

const char *causim_health_str(causim_health_t h) {
    switch (h) {
        case CAUSIM_HEALTH_HEALTHY:   return "HEALTHY";
        case CAUSIM_HEALTH_DEGRADED:  return "DEGRADED";
        case CAUSIM_HEALTH_FAULT:     return "FAULT";
        case CAUSIM_HEALTH_ISOLATED:  return "ISOLATED";
        case CAUSIM_HEALTH_RESETTING: return "RESETTING";
        default:                      return "UNKNOWN";
    }
}

static void init_builtin_agents(causim_sim_t *sim) {
    static const struct {
        const char *name;
        const char *domain;
    } builtins[4] = {
        { "HOST",   "host"   },
        { "DEVICE", "device" },
        { "DMA",    "dma"    },
        { "IRQ",    "irq"    }
    };
    sim->agent_count = 4U;
    for (size_t i = 0; i < 4U; ++i) {
        sim->agents[i].active = true;
        sim->agents[i].health = CAUSIM_HEALTH_HEALTHY;
        snprintf(sim->agents[i].name, sizeof(sim->agents[i].name), "%s", builtins[i].name);
        snprintf(sim->agents[i].domain, sizeof(sim->agents[i].domain), "%s", builtins[i].domain);
    }
}

#ifndef CAUSIM_NO_FIBERS
static void fiber_trampoline_c(void *arg1, void *arg2) {
    causim_sim_t *sim = (causim_sim_t *)arg1;
    causim_fiber_t *f = (causim_fiber_t *)arg2;

    CAUSIM_ASAN_FINISH_SWITCH(NULL, &sim->sched_stack_bottom, &sim->sched_stack_size);

    f->entry(sim, f->arg);
    f->state = CAUSIM_FIBER_FINISHED;

    sim->in_fiber = false;
    CAUSIM_ASAN_START_SWITCH(NULL, sim->sched_stack_bottom, sim->sched_stack_size);
    causim_ctx_swap(&f->ctx, &sim->sched_ctx);
}

static void switch_to_scheduler(causim_sim_t *sim) {
    causim_fiber_t *f = &sim->fibers[sim->current_fiber];
    sim->in_fiber = false;
    CAUSIM_ASAN_START_SWITCH(&f->asan_fake_stack,
                            sim->sched_stack_bottom, sim->sched_stack_size);
    causim_ctx_swap(&f->ctx, &sim->sched_ctx);
    CAUSIM_ASAN_FINISH_SWITCH(f->asan_fake_stack,
                             &sim->sched_stack_bottom, &sim->sched_stack_size);
}

static void switch_to_fiber(causim_sim_t *sim, causim_fiber_t *f) {
    sim->current_fiber = f->id;
    sim->in_fiber = true;
    f->state = CAUSIM_FIBER_RUNNING;

    CAUSIM_ASAN_START_SWITCH(&sim->sched_asan_fake_stack, f->stack_base, f->stack_size);
    causim_ctx_swap(&sim->sched_ctx, &f->ctx);
    CAUSIM_ASAN_FINISH_SWITCH(sim->sched_asan_fake_stack, NULL, NULL);

    sim->in_fiber = false;
}
#endif /* CAUSIM_NO_FIBERS */

causim_sim_t *causim_sim_create(uint64_t seed, const causim_config_t *cfg) {
    causim_cov_reset();
    causim_sim_t *sim = (causim_sim_t *)calloc(1, sizeof(*sim));
    if (!sim) {
        return NULL;
    }

    sim->seed = seed;
    sim->cfg = cfg ? *cfg : causim_config_default();
    causim_prng_seed(&sim->prng, seed);
    init_builtin_agents(sim);

    causim_vbus_init(&sim->vbus, sim);
    causim_virq_init(&sim->virq, sim);
    causim_checker_init(&sim->checker, sim);

    if (causim_trace_init(&sim->trace, sim, sim->cfg.enable_trace,
                         sim->cfg.max_trace_events) != CAUSIM_OK) {
        causim_vbus_deinit(&sim->vbus);
        free(sim);
        return NULL;
    }

    return sim;
}

void causim_sim_destroy(causim_sim_t *sim) {
    if (!sim) {
        return;
    }
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        free(sim->fibers[i].stack_base);
        sim->fibers[i].stack_base = NULL;
    }
    causim_vbus_deinit(&sim->vbus);
    causim_trace_deinit(&sim->trace);
    free(sim);
}

causim_vbus_t    *causim_sim_vbus(causim_sim_t *sim)    { return &sim->vbus; }
causim_virq_t    *causim_sim_virq(causim_sim_t *sim)    { return &sim->virq; }
causim_checker_t *causim_sim_checker(causim_sim_t *sim) { return &sim->checker; }
causim_trace_t   *causim_sim_trace(causim_sim_t *sim)   { return &sim->trace; }
causim_prng_t    *causim_sim_prng(causim_sim_t *sim)    { return &sim->prng; }

uint64_t         causim_sim_seed(const causim_sim_t *sim)          { return sim->seed; }
uint64_t         causim_sim_now_ns(const causim_sim_t *sim)        { return sim->now_ns; }
uint64_t         causim_sim_steps(const causim_sim_t *sim)         { return sim->steps; }
causim_fiber_id_t causim_sim_current_fiber(const causim_sim_t *sim) { return sim->current_fiber; }

causim_agent_id_t causim_sim_current_agent(const causim_sim_t *sim) {
    if (!sim) {
        return CAUSIM_AGENT_HOST;
    }
    if (!sim->in_fiber || sim->current_fiber >= sim->fiber_count) {
        return sim->external_agent;
    }
    return sim->fibers[sim->current_fiber].agent;
}

void causim_sim_set_external_agent(causim_sim_t *sim, causim_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count) {
        return;
    }
    sim->external_agent = agent;
}

int causim_sim_register_agent(causim_sim_t *sim, const char *name, const char *domain) {
    if (!sim || !name || name[0] == '\0') {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (sim->agent_count >= CAUSIM_MAX_AGENTS) {
        return CAUSIM_ERR_LIMIT;
    }
    causim_agent_id_t id = (causim_agent_id_t)sim->agent_count++;
    causim_agent_info_t *ai = &sim->agents[id];
    memset(ai, 0, sizeof(*ai));
    ai->active = true;
    ai->health = CAUSIM_HEALTH_HEALTHY;
    snprintf(ai->name, sizeof(ai->name), "%s", name);
    snprintf(ai->domain, sizeof(ai->domain), "%s", (domain && domain[0]) ? domain : "default");
    return (int)id;
}

size_t causim_sim_agent_count(const causim_sim_t *sim) {
    return sim ? sim->agent_count : 0U;
}

const char *causim_sim_agent_name(const causim_sim_t *sim, causim_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return "AGENT";
    }
    return sim->agents[agent].name;
}

const char *causim_sim_agent_domain(const causim_sim_t *sim, causim_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return "default";
    }
    return sim->agents[agent].domain;
}

void causim_sim_set_agent_health(causim_sim_t *sim, causim_agent_id_t agent,
                                 causim_health_t health, uint64_t flow_id,
                                 const char *reason) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return;
    }
    causim_health_t prev = sim->agents[agent].health;
    sim->agents[agent].health = health;
    causim_trace_record_flow(&sim->trace, CAUSIM_TRACE_HEALTH,
                             agent, sim->current_fiber, flow_id,
                             (uint64_t)prev, (uint64_t)health, 0U,
                             (reason && reason[0]) ? reason : causim_health_str(health));
}

causim_health_t causim_sim_get_agent_health(const causim_sim_t *sim, causim_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return CAUSIM_HEALTH_HEALTHY;
    }
    return sim->agents[agent].health;
}

static int spawn_impl(causim_sim_t *sim, const char *name, causim_agent_id_t agent,
                      causim_fiber_fn entry, void *arg, size_t stack_size, bool is_daemon) {
#ifdef CAUSIM_NO_FIBERS
    (void)sim;
    (void)name;
    (void)agent;
    (void)entry;
    (void)arg;
    (void)stack_size;
    (void)is_daemon;
    return CAUSIM_ERR_INVALID_ARG;
#else
    if (!sim || !entry || agent >= CAUSIM_MAX_AGENTS) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (stack_size == 0) {
        stack_size = CAUSIM_DEFAULT_STACK_SZ;
    }
    /* Round up stack size to 16-byte multiple. */
    stack_size = (stack_size + 15U) & ~(size_t)15U;

    /* Reuse any exited fiber slot before allocating a new slot. */
    causim_fiber_id_t id = CAUSIM_MAX_FIBERS;
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        if (sim->fibers[i].state == CAUSIM_FIBER_FINISHED &&
            (!sim->in_fiber || i != sim->current_fiber)) {
            id = (causim_fiber_id_t)i;
            break;
        }
    }
    if (id == CAUSIM_MAX_FIBERS) {
        if (sim->fiber_count >= CAUSIM_MAX_FIBERS) {
            return CAUSIM_ERR_LIMIT;
        }
        id = (causim_fiber_id_t)sim->fiber_count++;
    } else {
        free(sim->fibers[id].stack_base);
        sim->fibers[id].stack_base = NULL;
    }

    uint8_t *stack = (uint8_t *)malloc(stack_size);
    if (!stack) {
        return CAUSIM_ERR_NO_MEM;
    }

    causim_fiber_t *f = &sim->fibers[id];
    memset(f, 0, sizeof(*f));
    f->id = id;
    f->agent = agent;
    f->is_daemon = is_daemon;
    f->state = CAUSIM_FIBER_READY;
    f->entry = entry;
    f->arg = arg;
    f->stack_base = stack;
    f->stack_size = stack_size;
    snprintf(f->name, sizeof(f->name), "%s", name ? name : "fiber");

    causim_ctx_init(&f->ctx, stack, stack_size, fiber_trampoline_c, sim, f);
    return (int)id;
#endif
}

int causim_sim_spawn(causim_sim_t *sim, const char *name, causim_agent_id_t agent,
                    causim_fiber_fn entry, void *arg, size_t stack_size) {
    return spawn_impl(sim, name, agent, entry, arg, stack_size, false);
}

int causim_sim_spawn_daemon(causim_sim_t *sim, const char *name, causim_agent_id_t agent,
                           causim_fiber_fn entry, void *arg, size_t stack_size) {
    return spawn_impl(sim, name, agent, entry, arg, stack_size, true);
}

void causim_sim_yield(causim_sim_t *sim) {
#ifdef CAUSIM_NO_FIBERS
    (void)sim;
#else
    if (!sim || !sim->in_fiber) {
        return;
    }
    causim_fiber_t *f = &sim->fibers[sim->current_fiber];
    if (f->state == CAUSIM_FIBER_RUNNING) {
        f->state = CAUSIM_FIBER_READY;
    }
    switch_to_scheduler(sim);
#endif
}

void causim_sim_chaos_point(causim_sim_t *sim, const char *tag) {
    if (!sim || !sim->in_fiber || sim->failed) {
        return;
    }
    if (causim_prng_chance_ppm(&sim->prng, sim->cfg.chaos_yield_prob_ppm)) {
        (void)tag;
        causim_sim_yield(sim);
    }
}

void causim_sim_sleep_ns(causim_sim_t *sim, uint64_t delay_ns) {
#ifdef CAUSIM_NO_FIBERS
    (void)sim;
    (void)delay_ns;
#else
    if (!sim || !sim->in_fiber) {
        return;
    }
    causim_fiber_t *f = &sim->fibers[sim->current_fiber];
    f->state = CAUSIM_FIBER_SLEEPING;
    f->wake_ns = sim->now_ns + delay_ns;
    f->has_timeout = true;
    switch_to_scheduler(sim);
#endif
}

void causim_event_init(causim_event_t *ev) {
    if (!ev) {
        return;
    }
    ev->pending_signals = 0U;
    ev->waiter_mask = 0U;
}

bool causim_sim_wait_event(causim_sim_t *sim, causim_event_t *ev, uint64_t timeout_ns) {
#ifdef CAUSIM_NO_FIBERS
    (void)sim;
    (void)ev;
    (void)timeout_ns;
    return false;
#else
    if (!sim || !ev || !sim->in_fiber) {
        return false;
    }
    if (ev->pending_signals > 0U) {
        ev->pending_signals--;
        return true;
    }

    causim_fiber_t *f = &sim->fibers[sim->current_fiber];
    f->state = CAUSIM_FIBER_WAITING;
    f->wait_ev = ev;
    f->timed_out = false;
    ev->waiter_mask |= (1U << f->id);

    if (timeout_ns > 0U) {
        f->has_timeout = true;
        f->wake_ns = sim->now_ns + timeout_ns;
    } else {
        f->has_timeout = false;
        f->wake_ns = 0U;
    }

    switch_to_scheduler(sim);
    return !f->timed_out;
#endif
}

void causim_sim_signal_event(causim_sim_t *sim, causim_event_t *ev) {
    if (!sim || !ev) {
        return;
    }
    if (ev->waiter_mask != 0U) {
        /* Wake one waiter deterministically (lowest ID or PRNG-picked). */
        uint32_t waiters[CAUSIM_MAX_FIBERS];
        size_t n = 0U;
        for (size_t i = 0; i < sim->fiber_count; ++i) {
            if (ev->waiter_mask & (1U << i)) {
                waiters[n++] = (uint32_t)i;
            }
        }
        if (n > 0U) {
            uint32_t pick = waiters[causim_prng_range(&sim->prng, n)];
            causim_fiber_t *wf = &sim->fibers[pick];
            ev->waiter_mask &= ~(1U << pick);
            wf->wait_ev = NULL;
            wf->has_timeout = false;
            wf->timed_out = false;
            wf->state = CAUSIM_FIBER_READY;
            return;
        }
    }
    if (ev->pending_signals < UINT32_MAX) {
        ev->pending_signals++;
    }
}

int causim_sim_schedule_timer(causim_sim_t *sim, uint64_t delay_ns,
                             causim_timer_fn cb, void *arg) {
    if (!sim || !cb) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < CAUSIM_MAX_TIMERS; ++i) {
        if (!sim->timers[i].active) {
            sim->timers[i].active = true;
            sim->timers[i].fire_ns = sim->now_ns + delay_ns;
            sim->timers[i].seq = sim->next_timer_seq++;
            sim->timers[i].cb = cb;
            sim->timers[i].arg = arg;
            return CAUSIM_OK;
        }
    }
    return CAUSIM_ERR_LIMIT;
}

void causim_sim_mark_progress(causim_sim_t *sim) {
    if (!sim) {
        return;
    }
    sim->last_progress_step = sim->steps;
}

void causim_sim_fail(causim_sim_t *sim, causim_status_t code, const char *fmt, ...) {
    if (!sim || sim->failed) {
        return;
    }
    sim->failed = true;
    sim->fail_status = (code == CAUSIM_OK) ? CAUSIM_ERR_INVARIANT : code;

    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(sim->fail_reason, sizeof(sim->fail_reason), fmt, ap);
        va_end(ap);
    } else {
        snprintf(sim->fail_reason, sizeof(sim->fail_reason), "%s",
                 causim_status_str(sim->fail_status));
    }

    causim_trace_record(&sim->trace, CAUSIM_TRACE_FAIL,
                       causim_sim_current_agent(sim), sim->current_fiber,
                       0U, (uint64_t)(int64_t)sim->fail_status, 0U,
                       sim->fail_reason);

    if (sim->in_fiber) {
#ifndef CAUSIM_NO_FIBERS
        switch_to_scheduler(sim);
#endif
    }
}

bool causim_sim_is_failed(const causim_sim_t *sim) {
    return sim ? sim->failed : true;
}

causim_run_result_t causim_sim_result(const causim_sim_t *sim) {
    causim_run_result_t res;
    memset(&res, 0, sizeof(res));
    if (!sim) {
        res.status = CAUSIM_ERR_INVALID_ARG;
        snprintf(res.reason, sizeof(res.reason), "sim is NULL");
        return res;
    }
    res.status = sim->failed ? sim->fail_status : CAUSIM_OK;
    res.seed = sim->seed;
    res.steps = sim->steps;
    res.now_ns = sim->now_ns;
    if (sim->failed) {
        snprintf(res.reason, sizeof(res.reason), "%s", sim->fail_reason);
    } else {
        snprintf(res.reason, sizeof(res.reason), "PASS");
    }
    return res;
}

uint64_t causim_sim_next_event_ns(const causim_sim_t *sim) {
    if (!sim) {
        return UINT64_MAX;
    }
    uint64_t best = UINT64_MAX;
    for (size_t i = 0; i < CAUSIM_MAX_TIMERS; ++i) {
        if (sim->timers[i].active && sim->timers[i].fire_ns < best) {
            best = sim->timers[i].fire_ns;
        }
    }
    return best;
}

causim_status_t causim_sim_step_to_ns(causim_sim_t *sim, uint64_t target_ns) {
    if (!sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (sim->failed) {
        return sim->fail_status;
    }

    /* Advance deterministically through every timer firing <= target_ns. */
    while (!sim->failed) {
        int best = -1;
        for (size_t i = 0; i < CAUSIM_MAX_TIMERS; ++i) {
            if (!sim->timers[i].active || sim->timers[i].fire_ns > target_ns) {
                continue;
            }
            if (best < 0 ||
                sim->timers[i].fire_ns < sim->timers[best].fire_ns ||
                (sim->timers[i].fire_ns == sim->timers[best].fire_ns &&
                 sim->timers[i].seq < sim->timers[best].seq)) {
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }

        if (sim->timers[best].fire_ns > sim->now_ns) {
            sim->now_ns = sim->timers[best].fire_ns;
        }
        causim_timer_fn cb = sim->timers[best].cb;
        void *arg = sim->timers[best].arg;
        sim->timers[best].active = false;
        cb(sim, arg);
        if (sim->failed) {
            break;
        }

        causim_vbus_chaos_tick(&sim->vbus);
        if (sim->failed) {
            break;
        }
        if (!causim_checker_verify_all(&sim->checker)) {
            break;
        }
    }

    if (!sim->failed) {
        if (target_ns > sim->now_ns) {
            sim->now_ns = target_ns;
        }
        causim_vbus_chaos_tick(&sim->vbus);
    }

    if (!sim->failed) {
        (void)causim_checker_verify_all(&sim->checker);
    }

    if (!sim->failed) {
        sim->steps++;
        if (sim->cfg.livelock_step_limit > 0U &&
            (sim->steps - sim->last_progress_step) >= sim->cfg.livelock_step_limit) {
            causim_sim_fail(sim, CAUSIM_ERR_LIVELOCK,
                           "Livelock: no progress for %llu steps",
                           (unsigned long long)sim->cfg.livelock_step_limit);
        } else if (sim->cfg.max_steps > 0U && sim->steps >= sim->cfg.max_steps) {
            causim_sim_fail(sim, CAUSIM_ERR_LIVELOCK,
                           "Step limit reached (%llu steps)",
                           (unsigned long long)sim->cfg.max_steps);
        }
    }

    return sim->failed ? sim->fail_status : CAUSIM_OK;
}

#ifndef CAUSIM_NO_FIBERS
static bool all_non_daemon_finished(const causim_sim_t *sim) {
    bool has_non_daemon = false;
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        if (!sim->fibers[i].is_daemon) {
            has_non_daemon = true;
            if (sim->fibers[i].state != CAUSIM_FIBER_FINISHED) {
                return false;
            }
        }
    }
    return has_non_daemon;
}

static void fire_due_timers(causim_sim_t *sim) {
    for (;;) {
        int best = -1;
        for (size_t i = 0; i < CAUSIM_MAX_TIMERS; ++i) {
            if (!sim->timers[i].active || sim->timers[i].fire_ns > sim->now_ns) {
                continue;
            }
            if (best < 0 ||
                sim->timers[i].fire_ns < sim->timers[best].fire_ns ||
                (sim->timers[i].fire_ns == sim->timers[best].fire_ns &&
                 sim->timers[i].seq < sim->timers[best].seq)) {
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }
        causim_timer_fn cb = sim->timers[best].cb;
        void *arg = sim->timers[best].arg;
        sim->timers[best].active = false;
        cb(sim, arg);
        if (sim->failed) {
            break;
        }
    }
}

static void wake_due_fibers(causim_sim_t *sim) {
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        causim_fiber_t *f = &sim->fibers[i];
        if (f->state == CAUSIM_FIBER_SLEEPING && f->wake_ns <= sim->now_ns) {
            f->state = CAUSIM_FIBER_READY;
            f->has_timeout = false;
        } else if (f->state == CAUSIM_FIBER_WAITING && f->has_timeout &&
                   f->wake_ns <= sim->now_ns) {
            if (f->wait_ev) {
                f->wait_ev->waiter_mask &= ~(1U << f->id);
                f->wait_ev = NULL;
            }
            f->has_timeout = false;
            f->timed_out = true;
            f->state = CAUSIM_FIBER_READY;
        }
    }
}

static bool find_next_wakeup_ns(const causim_sim_t *sim, uint64_t *out_ns) {
    bool found = false;
    uint64_t best = UINT64_MAX;

    for (size_t i = 0; i < CAUSIM_MAX_TIMERS; ++i) {
        if (sim->timers[i].active && sim->timers[i].fire_ns < best) {
            best = sim->timers[i].fire_ns;
            found = true;
        }
    }
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        const causim_fiber_t *f = &sim->fibers[i];
        if ((f->state == CAUSIM_FIBER_SLEEPING ||
             (f->state == CAUSIM_FIBER_WAITING && f->has_timeout)) &&
            f->wake_ns < best) {
            best = f->wake_ns;
            found = true;
        }
    }
    if (found) {
        *out_ns = best;
    }
    return found;
}

causim_run_result_t causim_sim_run(causim_sim_t *sim) {
    causim_run_result_t res;
    memset(&res, 0, sizeof(res));
    if (!sim) {
        res.status = CAUSIM_ERR_INVALID_ARG;
        snprintf(res.reason, sizeof(res.reason), "sim is NULL");
        return res;
    }

    causim_virq_ensure_dispatcher(&sim->virq);

    while (!sim->failed) {
        if (all_non_daemon_finished(sim)) {
            break;
        }

        fire_due_timers(sim);
        if (sim->failed) {
            break;
        }
        wake_due_fibers(sim);
        causim_vbus_chaos_tick(&sim->vbus);
        if (sim->failed) {
            break;
        }

        causim_fiber_id_t ready[CAUSIM_MAX_FIBERS];
        size_t ready_cnt = 0U;
        for (size_t i = 0; i < sim->fiber_count; ++i) {
            if (sim->fibers[i].state == CAUSIM_FIBER_READY) {
                ready[ready_cnt++] = (causim_fiber_id_t)i;
            }
        }

        if (ready_cnt == 0U) {
            uint64_t next_ns = 0U;
            if (find_next_wakeup_ns(sim, &next_ns)) {
                if (next_ns > sim->now_ns) {
                    sim->now_ns = next_ns;
                }
                continue;
            }
            causim_sim_fail(sim, CAUSIM_ERR_DEADLOCK,
                           "Hard deadlock: all fibers blocked with no pending timers/IRQs");
            break;
        }

        causim_fiber_id_t pick = ready[causim_prng_range(&sim->prng, ready_cnt)];
        causim_fiber_t *f = &sim->fibers[pick];

        sim->now_ns += 1U + causim_prng_range(&sim->prng, 10U);
        causim_trace_record(&sim->trace, CAUSIM_TRACE_SCHED, f->agent, f->id,
                           0U, sim->steps, 0U, f->name);

        switch_to_fiber(sim, f);
        sim->steps++;

        if (sim->failed) {
            break;
        }

        if (!causim_checker_verify_all(&sim->checker)) {
            break;
        }

        if (sim->cfg.livelock_step_limit > 0U &&
            (sim->steps - sim->last_progress_step) >= sim->cfg.livelock_step_limit) {
            causim_sim_fail(sim, CAUSIM_ERR_LIVELOCK,
                           "Livelock: no progress for %llu steps",
                           (unsigned long long)sim->cfg.livelock_step_limit);
            break;
        }

        if (sim->cfg.max_steps > 0U && sim->steps >= sim->cfg.max_steps) {
            causim_sim_fail(sim, CAUSIM_ERR_LIVELOCK,
                           "Step limit reached (%llu steps)",
                           (unsigned long long)sim->cfg.max_steps);
            break;
        }
    }

    return causim_sim_result(sim);
}
#else
causim_run_result_t causim_sim_run(causim_sim_t *sim) {
    causim_run_result_t res = causim_sim_result(sim);
    if (sim && !sim->failed) {
        res.status = CAUSIM_ERR_INVALID_ARG;
        snprintf(res.reason, sizeof(res.reason),
                 "causim_sim_run requires fiber backend; use causim_sim_step_to_ns");
    }
    return res;
}
#endif /* CAUSIM_NO_FIBERS */
