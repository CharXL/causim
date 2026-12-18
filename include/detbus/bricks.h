#ifndef DETBUS_BRICKS_H
#define DETBUS_BRICKS_H

#include "detbus/types.h"
#include "detbus/kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Reusable Verification Bricks ("Oracles") for Protocol, Queue, Pool,
 * Memory-Safety, and Multi-Service Isolation Testing.
 *
 * All bricks are pure ISO C11, allocation-free, and work identically across
 * Fiber, Zephyr native_sim, and QEMU Co-Sim backends.
 * ============================================================================ */

/* ----------------------------------------------------------------------------
 * Brick 1: detbus_pair_tracker_t — Request / Response / Message Reconciliation
 *
 * Catches: dropped messages, duplicate replies, ghost/unknown IDs, cross-talk
 * (channel/tag mismatch), payload hash corruption, request timeouts, and
 * stale/late replies colliding with newer requests.
 * ---------------------------------------------------------------------------- */

#define DETBUS_PAIR_MAX_INFLIGHT 256U
#define DETBUS_PAIR_MAX_CANCELED 256U

typedef struct detbus_pair_entry {
    bool     active;
    uint64_t id;
    uint32_t channel;
    uint32_t tag;
    uint64_t payload_hash;
    uint64_t send_ts_ns;
    uint64_t deadline_ns; /* 0 = no deadline */
} detbus_pair_entry_t;

typedef struct detbus_pair_tracker {
    char                name[48];
    size_t              capacity;
    bool                allow_late_reply; /* If true, canceled IDs increment late_replies instead of failing */
    detbus_pair_entry_t entries[DETBUS_PAIR_MAX_INFLIGHT];
    uint64_t            canceled_ids[DETBUS_PAIR_MAX_CANCELED];
    size_t              canceled_count;
    size_t              canceled_head;
    size_t              inflight;
    size_t              peak_inflight;
    uint64_t            total_sent;
    uint64_t            total_matched;
    uint64_t            total_canceled;
    uint64_t            total_late_replies;
} detbus_pair_tracker_t;

void detbus_pair_tracker_init(detbus_pair_tracker_t *tr, const char *name,
                              size_t capacity, bool allow_late_reply);

/* Register an automatic per-step timeout invariant with detbus_checker. */
int  detbus_pair_tracker_attach(detbus_pair_tracker_t *tr, detbus_sim_t *sim);

bool detbus_pair_send(detbus_pair_tracker_t *tr, detbus_sim_t *sim,
                      uint64_t id, uint32_t channel, uint32_t tag,
                      uint64_t payload_hash, uint64_t timeout_ns);

bool detbus_pair_recv(detbus_pair_tracker_t *tr, detbus_sim_t *sim,
                      uint64_t id, uint32_t channel, uint32_t tag,
                      uint64_t payload_hash);

/* Mark an in-flight ID as canceled/timed-out on the sender side. */
bool detbus_pair_cancel(detbus_pair_tracker_t *tr, detbus_sim_t *sim, uint64_t id);

bool detbus_pair_check_timeouts(detbus_pair_tracker_t *tr, detbus_sim_t *sim);
bool detbus_pair_assert_drained(const detbus_pair_tracker_t *tr, detbus_sim_t *sim);

/* ----------------------------------------------------------------------------
 * Brick 2: detbus_ring_oracle_t — Ring / FIFO Wrap-Around & Ordering Oracle
 *
 * Catches: wrap-around corruption, duplicate pops, out-of-order pops,
 * silent overwrites (strict mode), or unexplained sequence gaps (overwrite mode).
 * ---------------------------------------------------------------------------- */

#define DETBUS_RING_ORACLE_MAX_CAP 512U

typedef struct detbus_ring_slot {
    uint64_t seq;
    uint64_t payload_hash;
} detbus_ring_slot_t;

typedef struct detbus_ring_oracle {
    char               name[48];
    size_t             capacity;
    bool               allow_overwrite;
    detbus_ring_slot_t slots[DETBUS_RING_ORACLE_MAX_CAP];
    size_t             head;
    size_t             tail;
    size_t             depth;
    size_t             peak_depth;
    uint64_t           total_pushed;
    uint64_t           total_popped;
    uint64_t           total_overwritten;
} detbus_ring_oracle_t;

void detbus_ring_oracle_init(detbus_ring_oracle_t *ro, const char *name,
                             size_t capacity, bool allow_overwrite);

bool detbus_ring_oracle_push(detbus_ring_oracle_t *ro, detbus_sim_t *sim,
                             uint64_t seq, uint64_t payload_hash);

bool detbus_ring_oracle_pop(detbus_ring_oracle_t *ro, detbus_sim_t *sim,
                            uint64_t seq, uint64_t payload_hash);

uint64_t detbus_ring_oracle_wraps(const detbus_ring_oracle_t *ro);
bool     detbus_ring_oracle_assert_drained(const detbus_ring_oracle_t *ro, detbus_sim_t *sim);

/* ----------------------------------------------------------------------------
 * Brick 3: detbus_pool_oracle_t — Shared Pool Exhaustion, Starvation & Leak Oracle
 *
 * Catches: resource leaks, double-free, unknown-free, over-capacity allocation,
 * and priority-inversion starvation where low-priority traffic exhausts a shared
 * pool and causes a critical/fatal-class allocation to fail.
 * ---------------------------------------------------------------------------- */

#define DETBUS_POOL_MAX_ITEMS   256U
#define DETBUS_POOL_NUM_CLASSES 4U

typedef enum detbus_pool_class {
    DETBUS_POOL_LOW      = 0,
    DETBUS_POOL_NORMAL   = 1,
    DETBUS_POOL_HIGH     = 2,
    DETBUS_POOL_CRITICAL = 3
} detbus_pool_class_t;

typedef struct detbus_pool_slot {
    bool                active;
    uint64_t            item_id;
    detbus_pool_class_t pclass;
} detbus_pool_slot_t;

typedef struct detbus_pool_oracle {
    char               name[48];
    size_t             total_capacity;
    size_t             critical_reserve; /* Minimum slots guaranteed available to CRITICAL */
    detbus_pool_slot_t slots[DETBUS_POOL_MAX_ITEMS];
    size_t             active_total;
    size_t             peak_total;
    size_t             active_by_class[DETBUS_POOL_NUM_CLASSES];
    uint64_t           alloc_ok_by_class[DETBUS_POOL_NUM_CLASSES];
    uint64_t           alloc_fail_by_class[DETBUS_POOL_NUM_CLASSES];
    uint64_t           frees_total;
} detbus_pool_oracle_t;

void detbus_pool_oracle_init(detbus_pool_oracle_t *po, const char *name,
                             size_t total_capacity, size_t critical_reserve);

int  detbus_pool_oracle_attach(detbus_pool_oracle_t *po, detbus_sim_t *sim);

/* Record an allocation attempt result from the firmware/DUT.
 * Fails immediately if a CRITICAL alloc failed while active_critical < critical_reserve,
 * or if total active exceeds capacity, or if item_id is already active. */
bool detbus_pool_oracle_on_alloc(detbus_pool_oracle_t *po, detbus_sim_t *sim,
                                 uint64_t item_id, detbus_pool_class_t pclass,
                                 bool succeeded);

/* Record a free from the firmware/DUT. Fails on double-free or unknown item_id. */
bool detbus_pool_oracle_on_free(detbus_pool_oracle_t *po, detbus_sim_t *sim,
                                uint64_t item_id);

bool detbus_pool_oracle_assert_drained(const detbus_pool_oracle_t *po, detbus_sim_t *sim);

/* ----------------------------------------------------------------------------
 * Brick 4: Memory Poison / Stale-Data Leak & Canary Guard Oracle
 *
 * Catches: uninitialized struct/slab words leaking into wire payloads (e.g.
 * stale 0xDEADBEEF on NULL/short payload), and out-of-bounds DMA/Bulk writes
 * clobbering adjacent memory regions.
 * ---------------------------------------------------------------------------- */

typedef struct detbus_canary_guard {
    char     name[48];
    uint8_t *base;
    size_t   guard_bytes;
    size_t   payload_bytes;
    uint8_t  canary_byte;
} detbus_canary_guard_t;

void detbus_poison_fill_u32(void *buf, size_t len, uint32_t pattern);

/* Fails sim if any aligned 32-bit word in buf[0..len) equals poison_u32. */
bool detbus_poison_check_no_u32(detbus_sim_t *sim, const char *name,
                                const void *buf, size_t len, uint32_t poison_u32);

/* Paints [base, base + guard_bytes) and [base + guard_bytes + payload_bytes, end)
 * with canary_byte. Caller uses payload region at detbus_canary_payload(g). */
void     detbus_canary_init(detbus_canary_guard_t *g, const char *name,
                            void *base, size_t guard_bytes, size_t payload_bytes,
                            uint8_t canary_byte);
void    *detbus_canary_payload(const detbus_canary_guard_t *g);
bool     detbus_canary_verify(const detbus_canary_guard_t *g, detbus_sim_t *sim);

/* ----------------------------------------------------------------------------
 * Brick 5: detbus_liveness_oracle_t — Per-Service Isolation & Progress Watchdog
 *
 * Catches: head-of-line blocking / shared workqueue starvation where stalling
 * one faulty consumer or VF freezes an independent healthy service/VF.
 * ---------------------------------------------------------------------------- */

#define DETBUS_LIVENESS_MAX_CHANNELS 16U

typedef struct detbus_liveness_ch {
    bool     used;
    char     name[32];
    bool     stalled;         /* True when intentionally blocked/paused by test */
    uint64_t max_stall_ns;    /* Max allowed virtual time without a beat while active */
    uint64_t last_beat_ns;
    uint64_t total_beats;
    uint64_t total_units;
    uint64_t max_gap_ns;
} detbus_liveness_ch_t;

typedef struct detbus_liveness_oracle {
    char                 name[48];
    detbus_liveness_ch_t channels[DETBUS_LIVENESS_MAX_CHANNELS];
    size_t               channel_count;
} detbus_liveness_oracle_t;

void detbus_liveness_init(detbus_liveness_oracle_t *lo, const char *name);

/* Register a service/VF channel; returns channel_id [0..15] or negative error. */
int  detbus_liveness_register(detbus_liveness_oracle_t *lo, detbus_sim_t *sim,
                              const char *ch_name, uint64_t max_stall_ns);

int  detbus_liveness_attach(detbus_liveness_oracle_t *lo, detbus_sim_t *sim);

void detbus_liveness_set_stalled(detbus_liveness_oracle_t *lo, detbus_sim_t *sim,
                                 int ch_id, bool stalled);

void detbus_liveness_beat(detbus_liveness_oracle_t *lo, detbus_sim_t *sim,
                          int ch_id, uint64_t units);

bool detbus_liveness_check(detbus_liveness_oracle_t *lo, detbus_sim_t *sim);

/* Utility: deterministic 64-bit FNV-1a payload hash helper for pair/ring bricks. */
uint64_t detbus_fnv1a64(const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_BRICKS_H */
