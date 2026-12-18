#ifndef CAUSIM_INTERNAL_H
#define CAUSIM_INTERNAL_H

#include "causim/causim.h"
#ifndef CAUSIM_NO_FIBERS
#include "kernel/ctx.h"
#endif

#define CAUSIM_MAX_TIMERS       256U
#define CAUSIM_MAX_STORE_BUF    128U
#define CAUSIM_MAX_IRQ_QUEUE    256U
#define CAUSIM_MAX_FSM_EDGES    64U

typedef struct causim_agent_info {
    bool            active;
    char            name[32];
    char            domain[32];
    causim_health_t health;
} causim_agent_info_t;

typedef enum causim_fiber_state {
    CAUSIM_FIBER_UNUSED = 0,
    CAUSIM_FIBER_READY,
    CAUSIM_FIBER_RUNNING,
    CAUSIM_FIBER_SLEEPING,
    CAUSIM_FIBER_WAITING,
    CAUSIM_FIBER_FINISHED
} causim_fiber_state_t;

typedef struct causim_fiber {
    causim_fiber_id_t    id;
    causim_agent_id_t    agent;
    char                 name[32];
    bool                 is_daemon;
    causim_fiber_state_t state;
    causim_fiber_fn      entry;
    void                *arg;
    uint8_t             *stack_base;
    size_t               stack_size;
#ifndef CAUSIM_NO_FIBERS
    causim_ctx_t         ctx;
#endif
    void                *asan_fake_stack;
    uint64_t             wake_ns;
    bool                 has_timeout;
    bool                 timed_out;
    causim_event_t      *wait_ev;
} causim_fiber_t;

typedef struct causim_timer {
    bool            active;
    uint64_t        fire_ns;
    uint64_t        seq;
    causim_timer_fn cb;
    void           *arg;
} causim_timer_t;

typedef struct causim_mmio_region {
    bool                 active;
    char                 name[32];
    uint64_t             base_addr;
    uint64_t             size;
    causim_mmio_read_fn  read_cb;
    causim_mmio_write_fn write_cb;
    void                *ctx;
} causim_mmio_region_t;

typedef struct causim_cacheline {
    bool     valid;
    bool     dirty;
    uint64_t dirty_mask;
    uint8_t  data[CAUSIM_CACHELINE_SIZE];
} causim_cacheline_t;

typedef struct causim_shm_region {
    bool                active;
    char                name[32];
    uint64_t            base_addr;
    size_t              size;
    bool                coherent;
    uint8_t            *ram;
    size_t              num_lines;
    causim_cacheline_t *caches[CAUSIM_MAX_AGENTS];
} causim_shm_region_t;

typedef struct causim_store_entry {
    uint32_t region_idx;
    uint64_t addr;
    uint16_t len;
    uint64_t seq;
    uint8_t  data[CAUSIM_CACHELINE_SIZE];
} causim_store_entry_t;

typedef struct causim_agent_storebuf {
    causim_store_entry_t entries[CAUSIM_MAX_STORE_BUF];
    size_t               count;
} causim_agent_storebuf_t;

struct causim_vbus {
    causim_sim_t           *sim;
    causim_mmio_region_t    mmio[CAUSIM_MAX_MMIO_REGIONS];
    size_t                  mmio_count;
    causim_shm_region_t     shm[CAUSIM_MAX_SHM_REGIONS];
    size_t                  shm_count;
    causim_agent_storebuf_t storebuf[CAUSIM_MAX_AGENTS];
    uint64_t                next_store_seq;
};

typedef struct causim_irq_entry {
    bool          registered;
    bool          masked;
    bool          pending_masked;
    uint64_t      masked_flow_id;
    causim_isr_fn isr;
    void         *ctx;
} causim_irq_entry_t;

typedef struct causim_irq_msg {
    uint32_t vector;
    uint64_t flow_id;
} causim_irq_msg_t;

typedef struct causim_irq_pending_slot {
    bool     in_use;
    uint32_t vector;
    uint64_t flow_id;
} causim_irq_pending_slot_t;

struct causim_virq {
    causim_sim_t              *sim;
    causim_irq_entry_t         vectors[CAUSIM_MAX_IRQ_VECTORS];
    causim_irq_fault_cfg_t     fault;
    causim_irq_stats_t         stats;
    causim_irq_msg_t           queue[CAUSIM_MAX_IRQ_QUEUE];
    size_t                     q_head;
    size_t                     q_tail;
    size_t                     q_count;
    causim_irq_pending_slot_t  timer_slots[CAUSIM_MAX_TIMERS];
    causim_event_t             q_ev;
    bool                       dispatcher_spawned;
    causim_virq_sink_fn        external_sink;
    void                      *external_sink_ctx;
};

typedef struct causim_invariant_entry {
    char                name[48];
    causim_invariant_fn fn;
    void               *ctx;
} causim_invariant_entry_t;

typedef struct causim_fsm_entry {
    char              name[48];
    uint32_t          current_state;
    causim_fsm_edge_t edges[CAUSIM_MAX_FSM_EDGES];
    size_t            num_edges;
} causim_fsm_entry_t;

struct causim_checker {
    causim_sim_t            *sim;
    causim_invariant_entry_t invariants[CAUSIM_MAX_INVARIANTS];
    size_t                   inv_count;
    causim_fsm_entry_t       fsms[CAUSIM_MAX_FSMS];
    size_t                   fsm_count;
};

struct causim_trace {
    causim_sim_t         *sim;
    causim_trace_event_t *events;
    size_t                capacity;
    size_t                count;
    uint64_t              next_flow_id;
    bool                  enabled;
};

struct causim_sim {
    uint64_t            seed;
    causim_config_t     cfg;
    causim_prng_t       prng;
    uint64_t            now_ns;
    uint64_t            steps;
    uint64_t            last_progress_step;
    bool                in_fiber;
    causim_fiber_id_t   current_fiber;
    causim_agent_id_t   external_agent;

    causim_agent_info_t agents[CAUSIM_MAX_AGENTS];
    size_t              agent_count;

#ifndef CAUSIM_NO_FIBERS
    causim_ctx_t        sched_ctx;
#endif
    void               *sched_asan_fake_stack;
    const void         *sched_stack_bottom;
    size_t              sched_stack_size;

    causim_fiber_t      fibers[CAUSIM_MAX_FIBERS];
    size_t              fiber_count;

    causim_timer_t      timers[CAUSIM_MAX_TIMERS];
    uint64_t            next_timer_seq;

    bool                failed;
    causim_status_t     fail_status;
    char                fail_reason[256];

    struct causim_vbus    vbus;
    struct causim_virq    virq;
    struct causim_checker checker;
    struct causim_trace   trace;
};

void causim_vbus_init(causim_vbus_t *bus, causim_sim_t *sim);
void causim_vbus_deinit(causim_vbus_t *bus);

void causim_virq_init(causim_virq_t *virq, causim_sim_t *sim);
void causim_virq_ensure_dispatcher(causim_virq_t *virq);

void causim_checker_init(causim_checker_t *chk, causim_sim_t *sim);

int  causim_trace_init(causim_trace_t *tr, causim_sim_t *sim, bool enabled, uint32_t max_events);
void causim_trace_deinit(causim_trace_t *tr);

#endif /* CAUSIM_INTERNAL_H */
