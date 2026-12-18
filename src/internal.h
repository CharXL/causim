#ifndef DETBUS_INTERNAL_H
#define DETBUS_INTERNAL_H

#include "detbus/detbus.h"
#ifndef DETBUS_NO_FIBERS
#include "kernel/ctx.h"
#endif

#define DETBUS_MAX_TIMERS       256U
#define DETBUS_MAX_STORE_BUF    128U
#define DETBUS_MAX_IRQ_QUEUE    256U
#define DETBUS_MAX_FSM_EDGES    64U

typedef struct detbus_agent_info {
    bool            active;
    char            name[32];
    char            domain[32];
    detbus_health_t health;
} detbus_agent_info_t;

typedef enum detbus_fiber_state {
    DETBUS_FIBER_UNUSED = 0,
    DETBUS_FIBER_READY,
    DETBUS_FIBER_RUNNING,
    DETBUS_FIBER_SLEEPING,
    DETBUS_FIBER_WAITING,
    DETBUS_FIBER_FINISHED
} detbus_fiber_state_t;

typedef struct detbus_fiber {
    detbus_fiber_id_t    id;
    detbus_agent_id_t    agent;
    char                 name[32];
    bool                 is_daemon;
    detbus_fiber_state_t state;
    detbus_fiber_fn      entry;
    void                *arg;
    uint8_t             *stack_base;
    size_t               stack_size;
#ifndef DETBUS_NO_FIBERS
    detbus_ctx_t         ctx;
#endif
    void                *asan_fake_stack;
    uint64_t             wake_ns;
    bool                 has_timeout;
    bool                 timed_out;
    detbus_event_t      *wait_ev;
} detbus_fiber_t;

typedef struct detbus_timer {
    bool            active;
    uint64_t        fire_ns;
    uint64_t        seq;
    detbus_timer_fn cb;
    void           *arg;
} detbus_timer_t;

typedef struct detbus_mmio_region {
    bool                 active;
    char                 name[32];
    uint64_t             base_addr;
    uint64_t             size;
    detbus_mmio_read_fn  read_cb;
    detbus_mmio_write_fn write_cb;
    void                *ctx;
} detbus_mmio_region_t;

typedef struct detbus_cacheline {
    bool     valid;
    bool     dirty;
    uint64_t dirty_mask;
    uint8_t  data[DETBUS_CACHELINE_SIZE];
} detbus_cacheline_t;

typedef struct detbus_shm_region {
    bool                active;
    char                name[32];
    uint64_t            base_addr;
    size_t              size;
    bool                coherent;
    uint8_t            *ram;
    size_t              num_lines;
    detbus_cacheline_t *caches[DETBUS_MAX_AGENTS];
} detbus_shm_region_t;

typedef struct detbus_store_entry {
    uint32_t region_idx;
    uint64_t addr;
    uint16_t len;
    uint64_t seq;
    uint8_t  data[DETBUS_CACHELINE_SIZE];
} detbus_store_entry_t;

typedef struct detbus_agent_storebuf {
    detbus_store_entry_t entries[DETBUS_MAX_STORE_BUF];
    size_t               count;
} detbus_agent_storebuf_t;

struct detbus_vbus {
    detbus_sim_t           *sim;
    detbus_mmio_region_t    mmio[DETBUS_MAX_MMIO_REGIONS];
    size_t                  mmio_count;
    detbus_shm_region_t     shm[DETBUS_MAX_SHM_REGIONS];
    size_t                  shm_count;
    detbus_agent_storebuf_t storebuf[DETBUS_MAX_AGENTS];
    uint64_t                next_store_seq;
};

typedef struct detbus_irq_entry {
    bool          registered;
    bool          masked;
    bool          pending_masked;
    uint64_t      masked_flow_id;
    detbus_isr_fn isr;
    void         *ctx;
} detbus_irq_entry_t;

typedef struct detbus_irq_msg {
    uint32_t vector;
    uint64_t flow_id;
} detbus_irq_msg_t;

typedef struct detbus_irq_pending_slot {
    bool     in_use;
    uint32_t vector;
    uint64_t flow_id;
} detbus_irq_pending_slot_t;

struct detbus_virq {
    detbus_sim_t              *sim;
    detbus_irq_entry_t         vectors[DETBUS_MAX_IRQ_VECTORS];
    detbus_irq_fault_cfg_t     fault;
    detbus_irq_stats_t         stats;
    detbus_irq_msg_t           queue[DETBUS_MAX_IRQ_QUEUE];
    size_t                     q_head;
    size_t                     q_tail;
    size_t                     q_count;
    detbus_irq_pending_slot_t  timer_slots[DETBUS_MAX_TIMERS];
    detbus_event_t             q_ev;
    bool                       dispatcher_spawned;
    detbus_virq_sink_fn        external_sink;
    void                      *external_sink_ctx;
};

typedef struct detbus_invariant_entry {
    char                name[48];
    detbus_invariant_fn fn;
    void               *ctx;
} detbus_invariant_entry_t;

typedef struct detbus_fsm_entry {
    char              name[48];
    uint32_t          current_state;
    detbus_fsm_edge_t edges[DETBUS_MAX_FSM_EDGES];
    size_t            num_edges;
} detbus_fsm_entry_t;

struct detbus_checker {
    detbus_sim_t            *sim;
    detbus_invariant_entry_t invariants[DETBUS_MAX_INVARIANTS];
    size_t                   inv_count;
    detbus_fsm_entry_t       fsms[DETBUS_MAX_FSMS];
    size_t                   fsm_count;
};

struct detbus_trace {
    detbus_sim_t         *sim;
    detbus_trace_event_t *events;
    size_t                capacity;
    size_t                count;
    uint64_t              next_flow_id;
    bool                  enabled;
};

struct detbus_sim {
    uint64_t            seed;
    detbus_config_t     cfg;
    detbus_prng_t       prng;
    uint64_t            now_ns;
    uint64_t            steps;
    uint64_t            last_progress_step;
    bool                in_fiber;
    detbus_fiber_id_t   current_fiber;
    detbus_agent_id_t   external_agent;

    detbus_agent_info_t agents[DETBUS_MAX_AGENTS];
    size_t              agent_count;

#ifndef DETBUS_NO_FIBERS
    detbus_ctx_t        sched_ctx;
#endif
    void               *sched_asan_fake_stack;
    const void         *sched_stack_bottom;
    size_t              sched_stack_size;

    detbus_fiber_t      fibers[DETBUS_MAX_FIBERS];
    size_t              fiber_count;

    detbus_timer_t      timers[DETBUS_MAX_TIMERS];
    uint64_t            next_timer_seq;

    bool                failed;
    detbus_status_t     fail_status;
    char                fail_reason[256];

    struct detbus_vbus    vbus;
    struct detbus_virq    virq;
    struct detbus_checker checker;
    struct detbus_trace   trace;
};

void detbus_vbus_init(detbus_vbus_t *bus, detbus_sim_t *sim);
void detbus_vbus_deinit(detbus_vbus_t *bus);

void detbus_virq_init(detbus_virq_t *virq, detbus_sim_t *sim);
void detbus_virq_ensure_dispatcher(detbus_virq_t *virq);

void detbus_checker_init(detbus_checker_t *chk, detbus_sim_t *sim);

int  detbus_trace_init(detbus_trace_t *tr, detbus_sim_t *sim, bool enabled, uint32_t max_events);
void detbus_trace_deinit(detbus_trace_t *tr);

#endif /* DETBUS_INTERNAL_H */
