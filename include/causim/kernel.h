#ifndef CAUSIM_KERNEL_H
#define CAUSIM_KERNEL_H

#include "causim/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct causim_prng {
    uint64_t s[4];
} causim_prng_t;

void     causim_prng_seed(causim_prng_t *rng, uint64_t seed);
uint64_t causim_prng_next_u64(causim_prng_t *rng);
uint64_t causim_prng_range(causim_prng_t *rng, uint64_t bound);
bool     causim_prng_chance_ppm(causim_prng_t *rng, uint32_t ppm);

typedef void (*causim_fiber_fn)(causim_sim_t *sim, void *arg);
typedef void (*causim_timer_fn)(causim_sim_t *sim, void *arg);

typedef struct causim_event {
    uint32_t pending_signals;
    uint32_t waiter_mask;
} causim_event_t;

typedef struct causim_run_result {
    causim_status_t status;
    uint64_t        seed;
    uint64_t        steps;
    uint64_t        now_ns;
    char            reason[256];
} causim_run_result_t;

causim_sim_t   *causim_sim_create(uint64_t seed, const causim_config_t *cfg);
void            causim_sim_destroy(causim_sim_t *sim);

causim_vbus_t    *causim_sim_vbus(causim_sim_t *sim);
causim_virq_t    *causim_sim_virq(causim_sim_t *sim);
causim_checker_t *causim_sim_checker(causim_sim_t *sim);
causim_trace_t   *causim_sim_trace(causim_sim_t *sim);
causim_prng_t    *causim_sim_prng(causim_sim_t *sim);

uint64_t          causim_sim_seed(const causim_sim_t *sim);
uint64_t          causim_sim_now_ns(const causim_sim_t *sim);
uint64_t          causim_sim_steps(const causim_sim_t *sim);
causim_fiber_id_t causim_sim_current_fiber(const causim_sim_t *sim);
causim_agent_id_t causim_sim_current_agent(const causim_sim_t *sim);

/* Dynamic IP module / fault-domain registration (agents 0..3 are pre-registered). */
int             causim_sim_register_agent(causim_sim_t *sim, const char *name,
                                          const char *domain);
size_t          causim_sim_agent_count(const causim_sim_t *sim);
const char     *causim_sim_agent_name(const causim_sim_t *sim, causim_agent_id_t agent);
const char     *causim_sim_agent_domain(const causim_sim_t *sim, causim_agent_id_t agent);
void            causim_sim_set_agent_health(causim_sim_t *sim, causim_agent_id_t agent,
                                            causim_health_t health, uint64_t flow_id,
                                            const char *reason);
causim_health_t causim_sim_get_agent_health(const causim_sim_t *sim, causim_agent_id_t agent);

int causim_sim_spawn(causim_sim_t *sim, const char *name, causim_agent_id_t agent,
                     causim_fiber_fn entry, void *arg, size_t stack_size);

/* Daemon fibers (e.g. device firmware loop / IRQ dispatcher) do not prevent normal exit
 * once all non-daemon fibers finish. */
int causim_sim_spawn_daemon(causim_sim_t *sim, const char *name, causim_agent_id_t agent,
                            causim_fiber_fn entry, void *arg, size_t stack_size);

causim_run_result_t causim_sim_run(causim_sim_t *sim);

/* External-clock / driven mode API (used by Zephyr native_sim and QEMU Co-Sim backends).
 * Instead of running the internal fiber loop, an external simulator owns virtual time
 * and advances causim monotonically in lockstep. */
uint64_t            causim_sim_next_event_ns(const causim_sim_t *sim);
causim_status_t     causim_sim_step_to_ns(causim_sim_t *sim, uint64_t target_ns);
bool                causim_sim_is_failed(const causim_sim_t *sim);
causim_run_result_t causim_sim_result(const causim_sim_t *sim);
void                causim_sim_set_external_agent(causim_sim_t *sim, causim_agent_id_t agent);

void causim_sim_yield(causim_sim_t *sim);
void causim_sim_chaos_point(causim_sim_t *sim, const char *tag);
void causim_sim_sleep_ns(causim_sim_t *sim, uint64_t delay_ns);

void causim_event_init(causim_event_t *ev);
/* Returns true if signaled, false if timed out. timeout_ns == 0 means wait forever. */
bool causim_sim_wait_event(causim_sim_t *sim, causim_event_t *ev, uint64_t timeout_ns);
void causim_sim_signal_event(causim_sim_t *sim, causim_event_t *ev);

int  causim_sim_schedule_timer(causim_sim_t *sim, uint64_t delay_ns,
                               causim_timer_fn cb, void *arg);

void causim_sim_mark_progress(causim_sim_t *sim);
void causim_sim_fail(causim_sim_t *sim, causim_status_t code, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_KERNEL_H */
