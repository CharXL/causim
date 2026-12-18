#ifndef DETBUS_KERNEL_H
#define DETBUS_KERNEL_H

#include "detbus/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct detbus_prng {
    uint64_t s[4];
} detbus_prng_t;

void     detbus_prng_seed(detbus_prng_t *rng, uint64_t seed);
uint64_t detbus_prng_next_u64(detbus_prng_t *rng);
uint64_t detbus_prng_range(detbus_prng_t *rng, uint64_t bound);
bool     detbus_prng_chance_ppm(detbus_prng_t *rng, uint32_t ppm);

typedef void (*detbus_fiber_fn)(detbus_sim_t *sim, void *arg);
typedef void (*detbus_timer_fn)(detbus_sim_t *sim, void *arg);

typedef struct detbus_event {
    uint32_t pending_signals;
    uint32_t waiter_mask;
} detbus_event_t;

typedef struct detbus_run_result {
    detbus_status_t status;
    uint64_t        seed;
    uint64_t        steps;
    uint64_t        now_ns;
    char            reason[256];
} detbus_run_result_t;

detbus_sim_t   *detbus_sim_create(uint64_t seed, const detbus_config_t *cfg);
void            detbus_sim_destroy(detbus_sim_t *sim);

detbus_vbus_t    *detbus_sim_vbus(detbus_sim_t *sim);
detbus_virq_t    *detbus_sim_virq(detbus_sim_t *sim);
detbus_checker_t *detbus_sim_checker(detbus_sim_t *sim);
detbus_trace_t   *detbus_sim_trace(detbus_sim_t *sim);
detbus_prng_t    *detbus_sim_prng(detbus_sim_t *sim);

uint64_t          detbus_sim_seed(const detbus_sim_t *sim);
uint64_t          detbus_sim_now_ns(const detbus_sim_t *sim);
uint64_t          detbus_sim_steps(const detbus_sim_t *sim);
detbus_fiber_id_t detbus_sim_current_fiber(const detbus_sim_t *sim);
detbus_agent_id_t detbus_sim_current_agent(const detbus_sim_t *sim);

/* Dynamic IP module / fault-domain registration (agents 0..3 are pre-registered). */
int             detbus_sim_register_agent(detbus_sim_t *sim, const char *name,
                                          const char *domain);
size_t          detbus_sim_agent_count(const detbus_sim_t *sim);
const char     *detbus_sim_agent_name(const detbus_sim_t *sim, detbus_agent_id_t agent);
const char     *detbus_sim_agent_domain(const detbus_sim_t *sim, detbus_agent_id_t agent);
void            detbus_sim_set_agent_health(detbus_sim_t *sim, detbus_agent_id_t agent,
                                            detbus_health_t health, uint64_t flow_id,
                                            const char *reason);
detbus_health_t detbus_sim_get_agent_health(const detbus_sim_t *sim, detbus_agent_id_t agent);

int detbus_sim_spawn(detbus_sim_t *sim, const char *name, detbus_agent_id_t agent,
                     detbus_fiber_fn entry, void *arg, size_t stack_size);

/* Daemon fibers (e.g. device firmware loop / IRQ dispatcher) do not prevent normal exit
 * once all non-daemon fibers finish. */
int detbus_sim_spawn_daemon(detbus_sim_t *sim, const char *name, detbus_agent_id_t agent,
                            detbus_fiber_fn entry, void *arg, size_t stack_size);

detbus_run_result_t detbus_sim_run(detbus_sim_t *sim);

/* External-clock / driven mode API (used by Zephyr native_sim and QEMU Co-Sim backends).
 * Instead of running the internal fiber loop, an external simulator owns virtual time
 * and advances detbus monotonically in lockstep. */
uint64_t            detbus_sim_next_event_ns(const detbus_sim_t *sim);
detbus_status_t     detbus_sim_step_to_ns(detbus_sim_t *sim, uint64_t target_ns);
bool                detbus_sim_is_failed(const detbus_sim_t *sim);
detbus_run_result_t detbus_sim_result(const detbus_sim_t *sim);
void                detbus_sim_set_external_agent(detbus_sim_t *sim, detbus_agent_id_t agent);

void detbus_sim_yield(detbus_sim_t *sim);
void detbus_sim_chaos_point(detbus_sim_t *sim, const char *tag);
void detbus_sim_sleep_ns(detbus_sim_t *sim, uint64_t delay_ns);

void detbus_event_init(detbus_event_t *ev);
/* Returns true if signaled, false if timed out. timeout_ns == 0 means wait forever. */
bool detbus_sim_wait_event(detbus_sim_t *sim, detbus_event_t *ev, uint64_t timeout_ns);
void detbus_sim_signal_event(detbus_sim_t *sim, detbus_event_t *ev);

int  detbus_sim_schedule_timer(detbus_sim_t *sim, uint64_t delay_ns,
                               detbus_timer_fn cb, void *arg);

void detbus_sim_mark_progress(detbus_sim_t *sim);
void detbus_sim_fail(detbus_sim_t *sim, detbus_status_t code, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_KERNEL_H */
