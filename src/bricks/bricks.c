#include "causim/bricks.h"
#include "causim/checker.h"
#include "causim/trace.h"

#include <stdio.h>
#include <string.h>

/* ============================================================================
 * Utility: FNV-1a 64-bit deterministic hash
 * ============================================================================ */

uint64_t causim_fnv1a64(const void *data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    const uint8_t *p = (const uint8_t *)data;
    if (!p) {
        return h;
    }
    for (size_t i = 0U; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* ============================================================================
 * Brick 1: causim_pair_tracker_t
 * ============================================================================ */

void causim_pair_tracker_init(causim_pair_tracker_t *tr, const char *name,
                              size_t capacity, bool allow_late_reply) {
    if (!tr) {
        return;
    }
    memset(tr, 0, sizeof(*tr));
    snprintf(tr->name, sizeof(tr->name), "%s", (name && name[0]) ? name : "pair");
    if (capacity == 0U || capacity > CAUSIM_PAIR_MAX_INFLIGHT) {
        capacity = CAUSIM_PAIR_MAX_INFLIGHT;
    }
    tr->capacity = capacity;
    tr->allow_late_reply = allow_late_reply;
}

static bool pair_is_canceled(const causim_pair_tracker_t *tr, uint64_t id) {
    size_t n = tr->canceled_count;
    if (n > CAUSIM_PAIR_MAX_CANCELED) {
        n = CAUSIM_PAIR_MAX_CANCELED;
    }
    for (size_t i = 0U; i < n; ++i) {
        if (tr->canceled_ids[i] == id) {
            return true;
        }
    }
    return false;
}

static bool pair_timeout_invariant(causim_sim_t *sim, void *ctx,
                                   char *err_buf, size_t err_buf_sz) {
    causim_pair_tracker_t *tr = (causim_pair_tracker_t *)ctx;
    uint64_t now_ns = causim_sim_now_ns(sim);
    for (size_t i = 0U; i < tr->capacity; ++i) {
        const causim_pair_entry_t *e = &tr->entries[i];
        if (e->active && e->deadline_ns > 0ULL && now_ns > e->deadline_ns) {
            snprintf(err_buf, err_buf_sz,
                     "pair[%s]: timeout on id=%llu ch=%u tag=%u (now=%llu > deadline=%llu)",
                     tr->name, (unsigned long long)e->id, e->channel, e->tag,
                     (unsigned long long)now_ns, (unsigned long long)e->deadline_ns);
            return false;
        }
    }
    return true;
}

int causim_pair_tracker_attach(causim_pair_tracker_t *tr, causim_sim_t *sim) {
    if (!tr || !sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    return causim_checker_add_invariant(causim_sim_checker(sim), tr->name,
                                        pair_timeout_invariant, tr);
}

bool causim_pair_send(causim_pair_tracker_t *tr, causim_sim_t *sim,
                      uint64_t id, uint32_t channel, uint32_t tag,
                      uint64_t payload_hash, uint64_t timeout_ns) {
    if (!tr || !sim) {
        return false;
    }
    size_t free_slot = tr->capacity;
    for (size_t i = 0U; i < tr->capacity; ++i) {
        if (tr->entries[i].active) {
            if (tr->entries[i].id == id) {
                causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                                "pair[%s]: duplicate in-flight send id=%llu",
                                tr->name, (unsigned long long)id);
                return false;
            }
        } else if (free_slot == tr->capacity) {
            free_slot = i;
        }
    }
    if (free_slot == tr->capacity) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "pair[%s]: in-flight capacity (%zu) exceeded on id=%llu",
                        tr->name, tr->capacity, (unsigned long long)id);
        return false;
    }

    uint64_t now_ns = causim_sim_now_ns(sim);
    causim_pair_entry_t *e = &tr->entries[free_slot];
    e->active = true;
    e->id = id;
    e->channel = channel;
    e->tag = tag;
    e->payload_hash = payload_hash;
    e->send_ts_ns = now_ns;
    e->deadline_ns = (timeout_ns > 0ULL) ? (now_ns + timeout_ns) : 0ULL;

    tr->inflight++;
    tr->total_sent++;
    if (tr->inflight > tr->peak_inflight) {
        tr->peak_inflight = tr->inflight;
    }
    causim_trace_counter(causim_sim_trace(sim), causim_sim_current_agent(sim),
                         tr->name, (uint64_t)tr->inflight);
    return true;
}

bool causim_pair_recv(causim_pair_tracker_t *tr, causim_sim_t *sim,
                      uint64_t id, uint32_t channel, uint32_t tag,
                      uint64_t payload_hash) {
    if (!tr || !sim) {
        return false;
    }
    for (size_t i = 0U; i < tr->capacity; ++i) {
        causim_pair_entry_t *e = &tr->entries[i];
        if (!e->active || e->id != id) {
            continue;
        }
        if (e->channel != channel || e->tag != tag) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "pair[%s]: cross-talk on id=%llu expected(ch=%u,tag=%u) got(ch=%u,tag=%u)",
                            tr->name, (unsigned long long)id,
                            e->channel, e->tag, channel, tag);
            return false;
        }
        if (e->payload_hash != payload_hash) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "pair[%s]: payload corruption on id=%llu expected=0x%llx got=0x%llx",
                            tr->name, (unsigned long long)id,
                            (unsigned long long)e->payload_hash,
                            (unsigned long long)payload_hash);
            return false;
        }
        e->active = false;
        tr->inflight--;
        tr->total_matched++;
        causim_trace_counter(causim_sim_trace(sim), causim_sim_current_agent(sim),
                             tr->name, (uint64_t)tr->inflight);
        return true;
    }

    if (pair_is_canceled(tr, id)) {
        tr->total_late_replies++;
        if (tr->allow_late_reply) {
            return true;
        }
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "pair[%s]: unexpected late reply for canceled id=%llu (ch=%u,tag=%u)",
                        tr->name, (unsigned long long)id, channel, tag);
        return false;
    }

    causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                    "pair[%s]: unknown or duplicate reply id=%llu (ch=%u,tag=%u)",
                    tr->name, (unsigned long long)id, channel, tag);
    return false;
}

bool causim_pair_cancel(causim_pair_tracker_t *tr, causim_sim_t *sim, uint64_t id) {
    if (!tr || !sim) {
        return false;
    }
    for (size_t i = 0U; i < tr->capacity; ++i) {
        if (tr->entries[i].active && tr->entries[i].id == id) {
            tr->entries[i].active = false;
            tr->inflight--;
            tr->total_canceled++;
            tr->canceled_ids[tr->canceled_head] = id;
            tr->canceled_head = (tr->canceled_head + 1U) % CAUSIM_PAIR_MAX_CANCELED;
            if (tr->canceled_count < CAUSIM_PAIR_MAX_CANCELED) {
                tr->canceled_count++;
            }
            return true;
        }
    }
    return false;
}

bool causim_pair_check_timeouts(causim_pair_tracker_t *tr, causim_sim_t *sim) {
    if (!tr || !sim) {
        return false;
    }
    char err[256];
    if (!pair_timeout_invariant(sim, tr, err, sizeof(err))) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT, "%s", err);
        return false;
    }
    return true;
}

bool causim_pair_assert_drained(const causim_pair_tracker_t *tr, causim_sim_t *sim) {
    if (!tr || !sim) {
        return false;
    }
    if (tr->inflight != 0U) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "pair[%s]: not drained at end of test (inflight=%zu, sent=%llu, matched=%llu)",
                        tr->name, tr->inflight,
                        (unsigned long long)tr->total_sent,
                        (unsigned long long)tr->total_matched);
        return false;
    }
    return true;
}

/* ============================================================================
 * Brick 2: causim_ring_oracle_t
 * ============================================================================ */

void causim_ring_oracle_init(causim_ring_oracle_t *ro, const char *name,
                             size_t capacity, bool allow_overwrite) {
    if (!ro) {
        return;
    }
    memset(ro, 0, sizeof(*ro));
    snprintf(ro->name, sizeof(ro->name), "%s", (name && name[0]) ? name : "ring");
    if (capacity == 0U || capacity > CAUSIM_RING_ORACLE_MAX_CAP) {
        capacity = CAUSIM_RING_ORACLE_MAX_CAP;
    }
    ro->capacity = capacity;
    ro->allow_overwrite = allow_overwrite;
}

bool causim_ring_oracle_push(causim_ring_oracle_t *ro, causim_sim_t *sim,
                             uint64_t seq, uint64_t payload_hash) {
    if (!ro || !sim) {
        return false;
    }
    if (ro->depth == ro->capacity) {
        if (!ro->allow_overwrite) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "ring[%s]: overflow push seq=%llu at capacity=%zu",
                            ro->name, (unsigned long long)seq, ro->capacity);
            return false;
        }
        /* Drop oldest entry cleanly and account for it */
        ro->head = (ro->head + 1U) % ro->capacity;
        ro->depth--;
        ro->total_overwritten++;
    }

    ro->slots[ro->tail].seq = seq;
    ro->slots[ro->tail].payload_hash = payload_hash;
    ro->tail = (ro->tail + 1U) % ro->capacity;
    ro->depth++;
    ro->total_pushed++;
    if (ro->depth > ro->peak_depth) {
        ro->peak_depth = ro->depth;
    }
    return true;
}

bool causim_ring_oracle_pop(causim_ring_oracle_t *ro, causim_sim_t *sim,
                            uint64_t seq, uint64_t payload_hash) {
    if (!ro || !sim) {
        return false;
    }
    if (ro->depth == 0U) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "ring[%s]: underflow/ghost pop seq=%llu from empty ring",
                        ro->name, (unsigned long long)seq);
        return false;
    }
    causim_ring_slot_t expected = ro->slots[ro->head];
    if (expected.seq != seq) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "ring[%s]: FIFO order mismatch expected seq=%llu got seq=%llu (overwritten=%llu)",
                        ro->name, (unsigned long long)expected.seq,
                        (unsigned long long)seq,
                        (unsigned long long)ro->total_overwritten);
        return false;
    }
    if (expected.payload_hash != payload_hash) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "ring[%s]: payload mismatch at seq=%llu expected=0x%llx got=0x%llx",
                        ro->name, (unsigned long long)seq,
                        (unsigned long long)expected.payload_hash,
                        (unsigned long long)payload_hash);
        return false;
    }
    ro->head = (ro->head + 1U) % ro->capacity;
    ro->depth--;
    ro->total_popped++;
    return true;
}

uint64_t causim_ring_oracle_wraps(const causim_ring_oracle_t *ro) {
    if (!ro || ro->capacity == 0U) {
        return 0ULL;
    }
    return ro->total_pushed / (uint64_t)ro->capacity;
}

bool causim_ring_oracle_assert_drained(const causim_ring_oracle_t *ro, causim_sim_t *sim) {
    if (!ro || !sim) {
        return false;
    }
    if (ro->depth != 0U) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "ring[%s]: not drained (depth=%zu, pushed=%llu, popped=%llu, overwritten=%llu)",
                        ro->name, ro->depth,
                        (unsigned long long)ro->total_pushed,
                        (unsigned long long)ro->total_popped,
                        (unsigned long long)ro->total_overwritten);
        return false;
    }
    return true;
}

/* ============================================================================
 * Brick 3: causim_pool_oracle_t
 * ============================================================================ */

void causim_pool_oracle_init(causim_pool_oracle_t *po, const char *name,
                             size_t total_capacity, size_t critical_reserve) {
    if (!po) {
        return;
    }
    memset(po, 0, sizeof(*po));
    snprintf(po->name, sizeof(po->name), "%s", (name && name[0]) ? name : "pool");
    if (total_capacity == 0U || total_capacity > CAUSIM_POOL_MAX_ITEMS) {
        total_capacity = CAUSIM_POOL_MAX_ITEMS;
    }
    po->total_capacity = total_capacity;
    po->critical_reserve = (critical_reserve > total_capacity) ? total_capacity : critical_reserve;
}

static bool pool_invariant(causim_sim_t *sim, void *ctx, char *err_buf, size_t err_buf_sz) {
    (void)sim;
    causim_pool_oracle_t *po = (causim_pool_oracle_t *)ctx;
    if (po->active_total > po->total_capacity) {
        snprintf(err_buf, err_buf_sz,
                 "pool[%s]: active_total=%zu exceeds capacity=%zu",
                 po->name, po->active_total, po->total_capacity);
        return false;
    }
    return true;
}

int causim_pool_oracle_attach(causim_pool_oracle_t *po, causim_sim_t *sim) {
    if (!po || !sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    return causim_checker_add_invariant(causim_sim_checker(sim), po->name,
                                        pool_invariant, po);
}

bool causim_pool_oracle_on_alloc(causim_pool_oracle_t *po, causim_sim_t *sim,
                                 uint64_t item_id, causim_pool_class_t pclass,
                                 bool succeeded) {
    if (!po || !sim) {
        return false;
    }
    unsigned int ci = ((unsigned int)pclass < CAUSIM_POOL_NUM_CLASSES)
                          ? (unsigned int)pclass
                          : (unsigned int)CAUSIM_POOL_NORMAL;

    if (!succeeded) {
        po->alloc_fail_by_class[ci]++;
        if (pclass == CAUSIM_POOL_CRITICAL &&
            po->active_by_class[CAUSIM_POOL_CRITICAL] < po->critical_reserve) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "pool[%s]: CRITICAL item_id=%llu STARVED (crit_active=%zu < reserve=%zu, total=%zu/%zu, low=%zu, norm=%zu, high=%zu)",
                            po->name, (unsigned long long)item_id,
                            po->active_by_class[CAUSIM_POOL_CRITICAL],
                            po->critical_reserve,
                            po->active_total, po->total_capacity,
                            po->active_by_class[CAUSIM_POOL_LOW],
                            po->active_by_class[CAUSIM_POOL_NORMAL],
                            po->active_by_class[CAUSIM_POOL_HIGH]);
            return false;
        }
        return true;
    }

    size_t free_slot = CAUSIM_POOL_MAX_ITEMS;
    for (size_t i = 0U; i < CAUSIM_POOL_MAX_ITEMS; ++i) {
        if (po->slots[i].active) {
            if (po->slots[i].item_id == item_id) {
                causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                                "pool[%s]: duplicate active alloc item_id=%llu",
                                po->name, (unsigned long long)item_id);
                return false;
            }
        } else if (free_slot == CAUSIM_POOL_MAX_ITEMS) {
            free_slot = i;
        }
    }

    if (po->active_total >= po->total_capacity || free_slot == CAUSIM_POOL_MAX_ITEMS) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "pool[%s]: alloc succeeded past capacity (%zu) for item_id=%llu",
                        po->name, po->total_capacity, (unsigned long long)item_id);
        return false;
    }

    po->slots[free_slot].active = true;
    po->slots[free_slot].item_id = item_id;
    po->slots[free_slot].pclass = (causim_pool_class_t)ci;
    po->active_total++;
    po->active_by_class[ci]++;
    po->alloc_ok_by_class[ci]++;
    if (po->active_total > po->peak_total) {
        po->peak_total = po->active_total;
    }
    causim_trace_counter(causim_sim_trace(sim), causim_sim_current_agent(sim),
                         po->name, (uint64_t)po->active_total);
    return true;
}

bool causim_pool_oracle_on_free(causim_pool_oracle_t *po, causim_sim_t *sim,
                                uint64_t item_id) {
    if (!po || !sim) {
        return false;
    }
    for (size_t i = 0U; i < CAUSIM_POOL_MAX_ITEMS; ++i) {
        if (po->slots[i].active && po->slots[i].item_id == item_id) {
            unsigned int ci = (unsigned int)po->slots[i].pclass;
            po->slots[i].active = false;
            po->active_total--;
            if (ci < CAUSIM_POOL_NUM_CLASSES && po->active_by_class[ci] > 0U) {
                po->active_by_class[ci]--;
            }
            po->frees_total++;
            causim_trace_counter(causim_sim_trace(sim), causim_sim_current_agent(sim),
                                 po->name, (uint64_t)po->active_total);
            return true;
        }
    }
    causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                    "pool[%s]: double-free or unknown item_id=%llu",
                    po->name, (unsigned long long)item_id);
    return false;
}

bool causim_pool_oracle_assert_drained(const causim_pool_oracle_t *po, causim_sim_t *sim) {
    if (!po || !sim) {
        return false;
    }
    if (po->active_total != 0U) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                        "pool[%s]: memory leak after drain (active=%zu, peak=%zu, frees=%llu)",
                        po->name, po->active_total, po->peak_total,
                        (unsigned long long)po->frees_total);
        return false;
    }
    return true;
}

/* ============================================================================
 * Brick 4: Memory Poison / Stale-Data Leak & Canary Guard Oracle
 * ============================================================================ */

void causim_poison_fill_u32(void *buf, size_t len, uint32_t pattern) {
    if (!buf || len == 0U) {
        return;
    }
    uint8_t *p = (uint8_t *)buf;
    size_t i = 0U;
    while (i + 4U <= len) {
        memcpy(p + i, &pattern, 4U);
        i += 4U;
    }
    for (; i < len; ++i) {
        p[i] = (uint8_t)((pattern >> (8U * (i & 3U))) & 0xFFU);
    }
}

bool causim_poison_check_no_u32(causim_sim_t *sim, const char *name,
                                const void *buf, size_t len, uint32_t poison_u32) {
    if (!sim || !buf) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)buf;
    for (size_t i = 0U; i + 4U <= len; i += 4U) {
        uint32_t w = 0U;
        memcpy(&w, p + i, 4U);
        if (w == poison_u32) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "poison[%s]: stale poison word 0x%08x leaked at offset %zu/%zu",
                            (name && name[0]) ? name : "buf",
                            poison_u32, i, len);
            return false;
        }
    }
    return true;
}

void causim_canary_init(causim_canary_guard_t *g, const char *name,
                        void *base, size_t guard_bytes, size_t payload_bytes,
                        uint8_t canary_byte) {
    if (!g || !base) {
        return;
    }
    memset(g, 0, sizeof(*g));
    snprintf(g->name, sizeof(g->name), "%s", (name && name[0]) ? name : "canary");
    g->base = (uint8_t *)base;
    g->guard_bytes = guard_bytes;
    g->payload_bytes = payload_bytes;
    g->canary_byte = canary_byte;
    if (guard_bytes > 0U) {
        memset(g->base, (int)canary_byte, guard_bytes);
        memset(g->base + guard_bytes + payload_bytes, (int)canary_byte, guard_bytes);
    }
}

void *causim_canary_payload(const causim_canary_guard_t *g) {
    if (!g || !g->base) {
        return NULL;
    }
    return g->base + g->guard_bytes;
}

bool causim_canary_verify(const causim_canary_guard_t *g, causim_sim_t *sim) {
    if (!g || !g->base || !sim) {
        return false;
    }
    for (size_t i = 0U; i < g->guard_bytes; ++i) {
        if (g->base[i] != g->canary_byte) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "canary[%s]: leading guard corrupted at -%zu (expected 0x%02x got 0x%02x)",
                            g->name, g->guard_bytes - i,
                            g->canary_byte, g->base[i]);
            return false;
        }
    }
    const uint8_t *tail = g->base + g->guard_bytes + g->payload_bytes;
    for (size_t i = 0U; i < g->guard_bytes; ++i) {
        if (tail[i] != g->canary_byte) {
            causim_sim_fail(sim, CAUSIM_ERR_INVARIANT,
                            "canary[%s]: trailing guard corrupted at +%zu (expected 0x%02x got 0x%02x)",
                            g->name, i, g->canary_byte, tail[i]);
            return false;
        }
    }
    return true;
}

/* ============================================================================
 * Brick 5: causim_liveness_oracle_t
 * ============================================================================ */

void causim_liveness_init(causim_liveness_oracle_t *lo, const char *name) {
    if (!lo) {
        return;
    }
    memset(lo, 0, sizeof(*lo));
    snprintf(lo->name, sizeof(lo->name), "%s", (name && name[0]) ? name : "liveness");
}

int causim_liveness_register(causim_liveness_oracle_t *lo, causim_sim_t *sim,
                             const char *ch_name, uint64_t max_stall_ns) {
    if (!lo || !sim || max_stall_ns == 0ULL) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (lo->channel_count >= CAUSIM_LIVENESS_MAX_CHANNELS) {
        return CAUSIM_ERR_LIMIT;
    }
    size_t id = lo->channel_count++;
    causim_liveness_ch_t *ch = &lo->channels[id];
    memset(ch, 0, sizeof(*ch));
    ch->used = true;
    snprintf(ch->name, sizeof(ch->name), "%s", (ch_name && ch_name[0]) ? ch_name : "ch");
    ch->max_stall_ns = max_stall_ns;
    ch->last_beat_ns = causim_sim_now_ns(sim);
    return (int)id;
}

static bool liveness_invariant(causim_sim_t *sim, void *ctx,
                               char *err_buf, size_t err_buf_sz) {
    causim_liveness_oracle_t *lo = (causim_liveness_oracle_t *)ctx;
    uint64_t now_ns = causim_sim_now_ns(sim);
    for (size_t i = 0U; i < lo->channel_count; ++i) {
        const causim_liveness_ch_t *ch = &lo->channels[i];
        if (!ch->used || ch->stalled) {
            continue;
        }
        if (now_ns > ch->last_beat_ns) {
            uint64_t gap = now_ns - ch->last_beat_ns;
            if (gap > ch->max_stall_ns) {
                snprintf(err_buf, err_buf_sz,
                         "liveness[%s]: channel '%s' starved for %llu ns (> max %llu ns, beats=%llu)",
                         lo->name, ch->name,
                         (unsigned long long)gap,
                         (unsigned long long)ch->max_stall_ns,
                         (unsigned long long)ch->total_beats);
                return false;
            }
        }
    }
    return true;
}

int causim_liveness_attach(causim_liveness_oracle_t *lo, causim_sim_t *sim) {
    if (!lo || !sim) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    return causim_checker_add_invariant(causim_sim_checker(sim), lo->name,
                                        liveness_invariant, lo);
}

void causim_liveness_set_stalled(causim_liveness_oracle_t *lo, causim_sim_t *sim,
                                 int ch_id, bool stalled) {
    if (!lo || !sim || ch_id < 0 || (size_t)ch_id >= lo->channel_count) {
        return;
    }
    causim_liveness_ch_t *ch = &lo->channels[(size_t)ch_id];
    bool was_stalled = ch->stalled;
    ch->stalled = stalled;
    if (was_stalled && !stalled) {
        /* Reset deadline baseline when resuming from intentional stall. */
        ch->last_beat_ns = causim_sim_now_ns(sim);
    }
}

void causim_liveness_beat(causim_liveness_oracle_t *lo, causim_sim_t *sim,
                          int ch_id, uint64_t units) {
    if (!lo || !sim || ch_id < 0 || (size_t)ch_id >= lo->channel_count) {
        return;
    }
    causim_liveness_ch_t *ch = &lo->channels[(size_t)ch_id];
    uint64_t now_ns = causim_sim_now_ns(sim);
    if (!ch->stalled && now_ns > ch->last_beat_ns) {
        uint64_t gap = now_ns - ch->last_beat_ns;
        if (gap > ch->max_gap_ns) {
            ch->max_gap_ns = gap;
        }
    }
    ch->last_beat_ns = now_ns;
    ch->total_beats++;
    ch->total_units += units;
}

bool causim_liveness_check(causim_liveness_oracle_t *lo, causim_sim_t *sim) {
    if (!lo || !sim) {
        return false;
    }
    char err[256];
    if (!liveness_invariant(sim, lo, err, sizeof(err))) {
        causim_sim_fail(sim, CAUSIM_ERR_INVARIANT, "%s", err);
        return false;
    }
    return true;
}
