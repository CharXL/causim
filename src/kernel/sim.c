#include "internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *detbus_status_str(detbus_status_t st) {
    switch (st) {
        case DETBUS_OK:                 return "OK";
        case DETBUS_ERR_INVALID_ARG:    return "INVALID_ARG";
        case DETBUS_ERR_NO_MEM:         return "NO_MEM";
        case DETBUS_ERR_LIMIT:          return "LIMIT";
        case DETBUS_ERR_DEADLOCK:       return "DEADLOCK";
        case DETBUS_ERR_LIVELOCK:       return "LIVELOCK";
        case DETBUS_ERR_INVARIANT:      return "INVARIANT_VIOLATION";
        case DETBUS_ERR_FSM:            return "FSM_VIOLATION";
        case DETBUS_ERR_CACHE_CONFLICT: return "CACHE_CONFLICT";
        case DETBUS_ERR_IO:             return "IO_ERROR";
        case DETBUS_ERR_BOUNDS:         return "BOUNDS_ERROR";
        default:                        return "UNKNOWN";
    }
}

const char *detbus_health_str(detbus_health_t h) {
    switch (h) {
        case DETBUS_HEALTH_HEALTHY:     return "HEALTHY";
        case DETBUS_HEALTH_DEGRADED_CE: return "DEGRADED_CE";
        case DETBUS_HEALTH_FAULT_UE:    return "FAULT_UE";
        case DETBUS_HEALTH_ISOLATED:    return "ISOLATED";
        case DETBUS_HEALTH_RESETTING:   return "RESETTING";
        default:                        return "UNKNOWN";
    }
}

static void init_builtin_agents(detbus_sim_t *sim) {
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
        sim->agents[i].health = DETBUS_HEALTH_HEALTHY;
        snprintf(sim->agents[i].name, sizeof(sim->agents[i].name), "%s", builtins[i].name);
        snprintf(sim->agents[i].domain, sizeof(sim->agents[i].domain), "%s", builtins[i].domain);
    }
}

#ifndef DETBUS_NO_FIBERS
static void fiber_trampoline_c(void *arg1, void *arg2) {
    detbus_sim_t *sim = (detbus_sim_t *)arg1;
    detbus_fiber_t *f = (detbus_fiber_t *)arg2;

    DETBUS_ASAN_FINISH_SWITCH(NULL, &sim->sched_stack_bottom, &sim->sched_stack_size);

    f->entry(sim, f->arg);
    f->state = DETBUS_FIBER_FINISHED;

    sim->in_fiber = false;
    DETBUS_ASAN_START_SWITCH(NULL, sim->sched_stack_bottom, sim->sched_stack_size);
    detbus_ctx_swap(&f->ctx, &sim->sched_ctx);
}

static void switch_to_scheduler(detbus_sim_t *sim) {
    detbus_fiber_t *f = &sim->fibers[sim->current_fiber];
    sim->in_fiber = false;
    DETBUS_ASAN_START_SWITCH(&f->asan_fake_stack,
                            sim->sched_stack_bottom, sim->sched_stack_size);
    detbus_ctx_swap(&f->ctx, &sim->sched_ctx);
    DETBUS_ASAN_FINISH_SWITCH(f->asan_fake_stack,
                             &sim->sched_stack_bottom, &sim->sched_stack_size);
}

static void switch_to_fiber(detbus_sim_t *sim, detbus_fiber_t *f) {
    sim->current_fiber = f->id;
    sim->in_fiber = true;
    f->state = DETBUS_FIBER_RUNNING;

    DETBUS_ASAN_START_SWITCH(&sim->sched_asan_fake_stack, f->stack_base, f->stack_size);
    detbus_ctx_swap(&sim->sched_ctx, &f->ctx);
    DETBUS_ASAN_FINISH_SWITCH(sim->sched_asan_fake_stack, NULL, NULL);

    sim->in_fiber = false;
}
#endif /* DETBUS_NO_FIBERS */

detbus_sim_t *detbus_sim_create(uint64_t seed, const detbus_config_t *cfg) {
    detbus_sim_t *sim = (detbus_sim_t *)calloc(1, sizeof(*sim));
    if (!sim) {
        return NULL;
    }

    sim->seed = seed;
    sim->cfg = cfg ? *cfg : detbus_config_default();
    detbus_prng_seed(&sim->prng, seed);
    init_builtin_agents(sim);

    detbus_vbus_init(&sim->vbus, sim);
    detbus_virq_init(&sim->virq, sim);
    detbus_checker_init(&sim->checker, sim);

    if (detbus_trace_init(&sim->trace, sim, sim->cfg.enable_trace,
                         sim->cfg.max_trace_events) != DETBUS_OK) {
        detbus_vbus_deinit(&sim->vbus);
        free(sim);
        return NULL;
    }

    return sim;
}

void detbus_sim_destroy(detbus_sim_t *sim) {
    if (!sim) {
        return;
    }
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        free(sim->fibers[i].stack_base);
        sim->fibers[i].stack_base = NULL;
    }
    detbus_vbus_deinit(&sim->vbus);
    detbus_trace_deinit(&sim->trace);
    free(sim);
}

detbus_vbus_t    *detbus_sim_vbus(detbus_sim_t *sim)    { return &sim->vbus; }
detbus_virq_t    *detbus_sim_virq(detbus_sim_t *sim)    { return &sim->virq; }
detbus_checker_t *detbus_sim_checker(detbus_sim_t *sim) { return &sim->checker; }
detbus_trace_t   *detbus_sim_trace(detbus_sim_t *sim)   { return &sim->trace; }
detbus_prng_t    *detbus_sim_prng(detbus_sim_t *sim)    { return &sim->prng; }

uint64_t         detbus_sim_seed(const detbus_sim_t *sim)          { return sim->seed; }
uint64_t         detbus_sim_now_ns(const detbus_sim_t *sim)        { return sim->now_ns; }
uint64_t         detbus_sim_steps(const detbus_sim_t *sim)         { return sim->steps; }
detbus_fiber_id_t detbus_sim_current_fiber(const detbus_sim_t *sim) { return sim->current_fiber; }

detbus_agent_id_t detbus_sim_current_agent(const detbus_sim_t *sim) {
    if (!sim) {
        return DETBUS_AGENT_HOST;
    }
    if (!sim->in_fiber || sim->current_fiber >= sim->fiber_count) {
        return sim->external_agent;
    }
    return sim->fibers[sim->current_fiber].agent;
}

void detbus_sim_set_external_agent(detbus_sim_t *sim, detbus_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count) {
        return;
    }
    sim->external_agent = agent;
}

int detbus_sim_register_agent(detbus_sim_t *sim, const char *name, const char *domain) {
    if (!sim || !name || name[0] == '\0') {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (sim->agent_count >= DETBUS_MAX_AGENTS) {
        return DETBUS_ERR_LIMIT;
    }
    detbus_agent_id_t id = (detbus_agent_id_t)sim->agent_count++;
    detbus_agent_info_t *ai = &sim->agents[id];
    memset(ai, 0, sizeof(*ai));
    ai->active = true;
    ai->health = DETBUS_HEALTH_HEALTHY;
    snprintf(ai->name, sizeof(ai->name), "%s", name);
    snprintf(ai->domain, sizeof(ai->domain), "%s", (domain && domain[0]) ? domain : "default");
    return (int)id;
}

size_t detbus_sim_agent_count(const detbus_sim_t *sim) {
    return sim ? sim->agent_count : 0U;
}

const char *detbus_sim_agent_name(const detbus_sim_t *sim, detbus_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return "AGENT";
    }
    return sim->agents[agent].name;
}

const char *detbus_sim_agent_domain(const detbus_sim_t *sim, detbus_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return "default";
    }
    return sim->agents[agent].domain;
}

void detbus_sim_set_agent_health(detbus_sim_t *sim, detbus_agent_id_t agent,
                                 detbus_health_t health, uint64_t flow_id,
                                 const char *reason) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return;
    }
    detbus_health_t prev = sim->agents[agent].health;
    sim->agents[agent].health = health;
    detbus_trace_record_flow(&sim->trace, DETBUS_TRACE_IP_HEALTH,
                             agent, sim->current_fiber, flow_id,
                             (uint64_t)prev, (uint64_t)health, 0U,
                             (reason && reason[0]) ? reason : detbus_health_str(health));
}

detbus_health_t detbus_sim_get_agent_health(const detbus_sim_t *sim, detbus_agent_id_t agent) {
    if (!sim || agent >= sim->agent_count || !sim->agents[agent].active) {
        return DETBUS_HEALTH_HEALTHY;
    }
    return sim->agents[agent].health;
}

static int spawn_impl(detbus_sim_t *sim, const char *name, detbus_agent_id_t agent,
                      detbus_fiber_fn entry, void *arg, size_t stack_size, bool is_daemon) {
#ifdef DETBUS_NO_FIBERS
    (void)sim;
    (void)name;
    (void)agent;
    (void)entry;
    (void)arg;
    (void)stack_size;
    (void)is_daemon;
    return DETBUS_ERR_INVALID_ARG;
#else
    if (!sim || !entry || agent >= DETBUS_MAX_AGENTS) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (stack_size == 0) {
        stack_size = DETBUS_DEFAULT_STACK_SZ;
    }
    /* Round up stack size to 16-byte multiple. */
    stack_size = (stack_size + 15U) & ~(size_t)15U;

    /* Reuse any exited fiber slot before allocating a new slot. */
    detbus_fiber_id_t id = DETBUS_MAX_FIBERS;
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        if (sim->fibers[i].state == DETBUS_FIBER_FINISHED &&
            (!sim->in_fiber || i != sim->current_fiber)) {
            id = (detbus_fiber_id_t)i;
            break;
        }
    }
    if (id == DETBUS_MAX_FIBERS) {
        if (sim->fiber_count >= DETBUS_MAX_FIBERS) {
            return DETBUS_ERR_LIMIT;
        }
        id = (detbus_fiber_id_t)sim->fiber_count++;
    } else {
        free(sim->fibers[id].stack_base);
        sim->fibers[id].stack_base = NULL;
    }

    uint8_t *stack = (uint8_t *)malloc(stack_size);
    if (!stack) {
        return DETBUS_ERR_NO_MEM;
    }

    detbus_fiber_t *f = &sim->fibers[id];
    memset(f, 0, sizeof(*f));
    f->id = id;
    f->agent = agent;
    f->is_daemon = is_daemon;
    f->state = DETBUS_FIBER_READY;
    f->entry = entry;
    f->arg = arg;
    f->stack_base = stack;
    f->stack_size = stack_size;
    snprintf(f->name, sizeof(f->name), "%s", name ? name : "fiber");

    detbus_ctx_init(&f->ctx, stack, stack_size, fiber_trampoline_c, sim, f);
    return (int)id;
#endif
}

int detbus_sim_spawn(detbus_sim_t *sim, const char *name, detbus_agent_id_t agent,
                    detbus_fiber_fn entry, void *arg, size_t stack_size) {
    return spawn_impl(sim, name, agent, entry, arg, stack_size, false);
}

int detbus_sim_spawn_daemon(detbus_sim_t *sim, const char *name, detbus_agent_id_t agent,
                           detbus_fiber_fn entry, void *arg, size_t stack_size) {
    return spawn_impl(sim, name, agent, entry, arg, stack_size, true);
}

void detbus_sim_yield(detbus_sim_t *sim) {
#ifdef DETBUS_NO_FIBERS
    (void)sim;
#else
    if (!sim || !sim->in_fiber) {
        return;
    }
    detbus_fiber_t *f = &sim->fibers[sim->current_fiber];
    if (f->state == DETBUS_FIBER_RUNNING) {
        f->state = DETBUS_FIBER_READY;
    }
    switch_to_scheduler(sim);
#endif
}

void detbus_sim_chaos_point(detbus_sim_t *sim, const char *tag) {
    if (!sim || !sim->in_fiber || sim->failed) {
        return;
    }
    if (detbus_prng_chance_ppm(&sim->prng, sim->cfg.chaos_yield_prob_ppm)) {
        (void)tag;
        detbus_sim_yield(sim);
    }
}

void detbus_sim_sleep_ns(detbus_sim_t *sim, uint64_t delay_ns) {
#ifdef DETBUS_NO_FIBERS
    (void)sim;
    (void)delay_ns;
#else
    if (!sim || !sim->in_fiber) {
        return;
    }
    detbus_fiber_t *f = &sim->fibers[sim->current_fiber];
    f->state = DETBUS_FIBER_SLEEPING;
    f->wake_ns = sim->now_ns + delay_ns;
    f->has_timeout = true;
    switch_to_scheduler(sim);
#endif
}

void detbus_event_init(detbus_event_t *ev) {
    if (!ev) {
        return;
    }
    ev->pending_signals = 0U;
    ev->waiter_mask = 0U;
}

bool detbus_sim_wait_event(detbus_sim_t *sim, detbus_event_t *ev, uint64_t timeout_ns) {
#ifdef DETBUS_NO_FIBERS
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

    detbus_fiber_t *f = &sim->fibers[sim->current_fiber];
    f->state = DETBUS_FIBER_WAITING;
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

void detbus_sim_signal_event(detbus_sim_t *sim, detbus_event_t *ev) {
    if (!sim || !ev) {
        return;
    }
    if (ev->waiter_mask != 0U) {
        /* Wake one waiter deterministically (lowest ID or PRNG-picked). */
        uint32_t waiters[DETBUS_MAX_FIBERS];
        size_t n = 0U;
        for (size_t i = 0; i < sim->fiber_count; ++i) {
            if (ev->waiter_mask & (1U << i)) {
                waiters[n++] = (uint32_t)i;
            }
        }
        if (n > 0U) {
            uint32_t pick = waiters[detbus_prng_range(&sim->prng, n)];
            detbus_fiber_t *wf = &sim->fibers[pick];
            ev->waiter_mask &= ~(1U << pick);
            wf->wait_ev = NULL;
            wf->has_timeout = false;
            wf->timed_out = false;
            wf->state = DETBUS_FIBER_READY;
            return;
        }
    }
    if (ev->pending_signals < UINT32_MAX) {
        ev->pending_signals++;
    }
}

int detbus_sim_schedule_timer(detbus_sim_t *sim, uint64_t delay_ns,
                             detbus_timer_fn cb, void *arg) {
    if (!sim || !cb) {
        return DETBUS_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < DETBUS_MAX_TIMERS; ++i) {
        if (!sim->timers[i].active) {
            sim->timers[i].active = true;
            sim->timers[i].fire_ns = sim->now_ns + delay_ns;
            sim->timers[i].seq = sim->next_timer_seq++;
            sim->timers[i].cb = cb;
            sim->timers[i].arg = arg;
            return DETBUS_OK;
        }
    }
    return DETBUS_ERR_LIMIT;
}

void detbus_sim_mark_progress(detbus_sim_t *sim) {
    if (!sim) {
        return;
    }
    sim->last_progress_step = sim->steps;
}

void detbus_sim_fail(detbus_sim_t *sim, detbus_status_t code, const char *fmt, ...) {
    if (!sim || sim->failed) {
        return;
    }
    sim->failed = true;
    sim->fail_status = (code == DETBUS_OK) ? DETBUS_ERR_INVARIANT : code;

    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(sim->fail_reason, sizeof(sim->fail_reason), fmt, ap);
        va_end(ap);
    } else {
        snprintf(sim->fail_reason, sizeof(sim->fail_reason), "%s",
                 detbus_status_str(sim->fail_status));
    }

    detbus_trace_record(&sim->trace, DETBUS_TRACE_FAIL,
                       detbus_sim_current_agent(sim), sim->current_fiber,
                       0U, (uint64_t)(int64_t)sim->fail_status, 0U,
                       sim->fail_reason);

    if (sim->in_fiber) {
#ifndef DETBUS_NO_FIBERS
        switch_to_scheduler(sim);
#endif
    }
}

bool detbus_sim_is_failed(const detbus_sim_t *sim) {
    return sim ? sim->failed : true;
}

detbus_run_result_t detbus_sim_result(const detbus_sim_t *sim) {
    detbus_run_result_t res;
    memset(&res, 0, sizeof(res));
    if (!sim) {
        res.status = DETBUS_ERR_INVALID_ARG;
        snprintf(res.reason, sizeof(res.reason), "sim is NULL");
        return res;
    }
    res.status = sim->failed ? sim->fail_status : DETBUS_OK;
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

uint64_t detbus_sim_next_event_ns(const detbus_sim_t *sim) {
    if (!sim) {
        return UINT64_MAX;
    }
    uint64_t best = UINT64_MAX;
    for (size_t i = 0; i < DETBUS_MAX_TIMERS; ++i) {
        if (sim->timers[i].active && sim->timers[i].fire_ns < best) {
            best = sim->timers[i].fire_ns;
        }
    }
    return best;
}

detbus_status_t detbus_sim_step_to_ns(detbus_sim_t *sim, uint64_t target_ns) {
    if (!sim) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (sim->failed) {
        return sim->fail_status;
    }

    /* Advance deterministically through every timer firing <= target_ns. */
    while (!sim->failed) {
        int best = -1;
        for (size_t i = 0; i < DETBUS_MAX_TIMERS; ++i) {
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
        detbus_timer_fn cb = sim->timers[best].cb;
        void *arg = sim->timers[best].arg;
        sim->timers[best].active = false;
        cb(sim, arg);
        if (sim->failed) {
            break;
        }

        detbus_vbus_chaos_tick(&sim->vbus);
        if (sim->failed) {
            break;
        }
        if (!detbus_checker_verify_all(&sim->checker)) {
            break;
        }
    }

    if (!sim->failed) {
        if (target_ns > sim->now_ns) {
            sim->now_ns = target_ns;
        }
        detbus_vbus_chaos_tick(&sim->vbus);
    }

    if (!sim->failed) {
        (void)detbus_checker_verify_all(&sim->checker);
    }

    if (!sim->failed) {
        sim->steps++;
        if (sim->cfg.livelock_step_limit > 0U &&
            (sim->steps - sim->last_progress_step) >= sim->cfg.livelock_step_limit) {
            detbus_sim_fail(sim, DETBUS_ERR_LIVELOCK,
                           "Livelock: no progress for %llu steps",
                           (unsigned long long)sim->cfg.livelock_step_limit);
        } else if (sim->cfg.max_steps > 0U && sim->steps >= sim->cfg.max_steps) {
            detbus_sim_fail(sim, DETBUS_ERR_LIVELOCK,
                           "Step limit reached (%llu steps)",
                           (unsigned long long)sim->cfg.max_steps);
        }
    }

    return sim->failed ? sim->fail_status : DETBUS_OK;
}

#ifndef DETBUS_NO_FIBERS
static bool all_non_daemon_finished(const detbus_sim_t *sim) {
    bool has_non_daemon = false;
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        if (!sim->fibers[i].is_daemon) {
            has_non_daemon = true;
            if (sim->fibers[i].state != DETBUS_FIBER_FINISHED) {
                return false;
            }
        }
    }
    return has_non_daemon;
}

static void fire_due_timers(detbus_sim_t *sim) {
    for (;;) {
        int best = -1;
        for (size_t i = 0; i < DETBUS_MAX_TIMERS; ++i) {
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
        detbus_timer_fn cb = sim->timers[best].cb;
        void *arg = sim->timers[best].arg;
        sim->timers[best].active = false;
        cb(sim, arg);
        if (sim->failed) {
            break;
        }
    }
}

static void wake_due_fibers(detbus_sim_t *sim) {
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        detbus_fiber_t *f = &sim->fibers[i];
        if (f->state == DETBUS_FIBER_SLEEPING && f->wake_ns <= sim->now_ns) {
            f->state = DETBUS_FIBER_READY;
            f->has_timeout = false;
        } else if (f->state == DETBUS_FIBER_WAITING && f->has_timeout &&
                   f->wake_ns <= sim->now_ns) {
            if (f->wait_ev) {
                f->wait_ev->waiter_mask &= ~(1U << f->id);
                f->wait_ev = NULL;
            }
            f->has_timeout = false;
            f->timed_out = true;
            f->state = DETBUS_FIBER_READY;
        }
    }
}

static bool find_next_wakeup_ns(const detbus_sim_t *sim, uint64_t *out_ns) {
    bool found = false;
    uint64_t best = UINT64_MAX;

    for (size_t i = 0; i < DETBUS_MAX_TIMERS; ++i) {
        if (sim->timers[i].active && sim->timers[i].fire_ns < best) {
            best = sim->timers[i].fire_ns;
            found = true;
        }
    }
    for (size_t i = 0; i < sim->fiber_count; ++i) {
        const detbus_fiber_t *f = &sim->fibers[i];
        if ((f->state == DETBUS_FIBER_SLEEPING ||
             (f->state == DETBUS_FIBER_WAITING && f->has_timeout)) &&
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

detbus_run_result_t detbus_sim_run(detbus_sim_t *sim) {
    detbus_run_result_t res;
    memset(&res, 0, sizeof(res));
    if (!sim) {
        res.status = DETBUS_ERR_INVALID_ARG;
        snprintf(res.reason, sizeof(res.reason), "sim is NULL");
        return res;
    }

    detbus_virq_ensure_dispatcher(&sim->virq);

    while (!sim->failed) {
        if (all_non_daemon_finished(sim)) {
            break;
        }

        fire_due_timers(sim);
        if (sim->failed) {
            break;
        }
        wake_due_fibers(sim);
        detbus_vbus_chaos_tick(&sim->vbus);
        if (sim->failed) {
            break;
        }

        detbus_fiber_id_t ready[DETBUS_MAX_FIBERS];
        size_t ready_cnt = 0U;
        for (size_t i = 0; i < sim->fiber_count; ++i) {
            if (sim->fibers[i].state == DETBUS_FIBER_READY) {
                ready[ready_cnt++] = (detbus_fiber_id_t)i;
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
            detbus_sim_fail(sim, DETBUS_ERR_DEADLOCK,
                           "Hard deadlock: all fibers blocked with no pending timers/IRQs");
            break;
        }

        detbus_fiber_id_t pick = ready[detbus_prng_range(&sim->prng, ready_cnt)];
        detbus_fiber_t *f = &sim->fibers[pick];

        sim->now_ns += 1U + detbus_prng_range(&sim->prng, 10U);
        detbus_trace_record(&sim->trace, DETBUS_TRACE_SCHED, f->agent, f->id,
                           0U, sim->steps, 0U, f->name);

        switch_to_fiber(sim, f);
        sim->steps++;

        if (sim->failed) {
            break;
        }

        if (!detbus_checker_verify_all(&sim->checker)) {
            break;
        }

        if (sim->cfg.livelock_step_limit > 0U &&
            (sim->steps - sim->last_progress_step) >= sim->cfg.livelock_step_limit) {
            detbus_sim_fail(sim, DETBUS_ERR_LIVELOCK,
                           "Livelock: no progress for %llu steps",
                           (unsigned long long)sim->cfg.livelock_step_limit);
            break;
        }

        if (sim->cfg.max_steps > 0U && sim->steps >= sim->cfg.max_steps) {
            detbus_sim_fail(sim, DETBUS_ERR_LIVELOCK,
                           "Step limit reached (%llu steps)",
                           (unsigned long long)sim->cfg.max_steps);
            break;
        }
    }

    return detbus_sim_result(sim);
}
#else
detbus_run_result_t detbus_sim_run(detbus_sim_t *sim) {
    detbus_run_result_t res = detbus_sim_result(sim);
    if (sim && !sim->failed) {
        res.status = DETBUS_ERR_INVALID_ARG;
        snprintf(res.reason, sizeof(res.reason),
                 "detbus_sim_run requires fiber backend; use detbus_sim_step_to_ns");
    }
    return res;
}
#endif /* DETBUS_NO_FIBERS */
