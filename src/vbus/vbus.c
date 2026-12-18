#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void causim_vbus_init(causim_vbus_t *bus, causim_sim_t *sim) {
    memset(bus, 0, sizeof(*bus));
    bus->sim = sim;
}

void causim_vbus_deinit(causim_vbus_t *bus) {
    if (!bus) {
        return;
    }
    for (size_t i = 0; i < bus->shm_count; ++i) {
        free(bus->shm[i].ram);
        bus->shm[i].ram = NULL;
        for (size_t a = 0; a < CAUSIM_MAX_AGENTS; ++a) {
            free(bus->shm[i].caches[a]);
            bus->shm[i].caches[a] = NULL;
        }
    }
}

int causim_vbus_register_mmio(causim_vbus_t *bus, const char *name,
                             uint64_t base_addr, uint64_t size,
                             causim_mmio_read_fn read_cb,
                             causim_mmio_write_fn write_cb,
                             void *ctx) {
    if (!bus || size == 0U) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (bus->mmio_count >= CAUSIM_MAX_MMIO_REGIONS) {
        return CAUSIM_ERR_LIMIT;
    }
    causim_mmio_region_t *r = &bus->mmio[bus->mmio_count++];
    memset(r, 0, sizeof(*r));
    r->active = true;
    snprintf(r->name, sizeof(r->name), "%s", name ? name : "mmio");
    r->base_addr = base_addr;
    r->size = size;
    r->read_cb = read_cb;
    r->write_cb = write_cb;
    r->ctx = ctx;
    return CAUSIM_OK;
}

int causim_vbus_register_shm(causim_vbus_t *bus, const char *name,
                            uint64_t base_addr, size_t size, bool coherent) {
    if (!bus || size == 0U) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    if (bus->shm_count >= CAUSIM_MAX_SHM_REGIONS) {
        return CAUSIM_ERR_LIMIT;
    }

    uint8_t *ram = (uint8_t *)calloc(1, size);
    if (!ram) {
        return CAUSIM_ERR_NO_MEM;
    }

    size_t num_lines = (size + CAUSIM_CACHELINE_SIZE - 1U) / CAUSIM_CACHELINE_SIZE;
    causim_shm_region_t *r = &bus->shm[bus->shm_count];
    memset(r, 0, sizeof(*r));
    r->active = true;
    snprintf(r->name, sizeof(r->name), "%s", name ? name : "shm");
    r->base_addr = base_addr;
    r->size = size;
    r->coherent = coherent;
    r->ram = ram;
    r->num_lines = num_lines;

    if (!coherent) {
        for (size_t a = 0; a < CAUSIM_MAX_AGENTS; ++a) {
            r->caches[a] = (causim_cacheline_t *)calloc(num_lines, sizeof(causim_cacheline_t));
            if (!r->caches[a]) {
                for (size_t k = 0; k < a; ++k) {
                    free(r->caches[k]);
                    r->caches[k] = NULL;
                }
                free(ram);
                memset(r, 0, sizeof(*r));
                return CAUSIM_ERR_NO_MEM;
            }
        }
    }

    bus->shm_count++;
    return CAUSIM_OK;
}

static causim_mmio_region_t *find_mmio(causim_vbus_t *bus, uint64_t addr, uint64_t len) {
    for (size_t i = 0; i < bus->mmio_count; ++i) {
        causim_mmio_region_t *r = &bus->mmio[i];
        if (r->active && addr >= r->base_addr &&
            (addr - r->base_addr) + len <= r->size) {
            return r;
        }
    }
    return NULL;
}

static int find_shm_idx(const causim_vbus_t *bus, uint64_t addr, size_t len) {
    for (size_t i = 0; i < bus->shm_count; ++i) {
        const causim_shm_region_t *r = &bus->shm[i];
        if (r->active && addr >= r->base_addr &&
            (addr - r->base_addr) + len <= r->size) {
            return (int)i;
        }
    }
    return -1;
}

static void commit_chunk_to_cache_or_ram(causim_vbus_t *bus, causim_agent_id_t agent,
                                         uint32_t ridx, uint64_t addr,
                                         const uint8_t *data, size_t len) {
    causim_shm_region_t *r = &bus->shm[ridx];
    size_t off = (size_t)(addr - r->base_addr);

    if (r->coherent || !bus->sim->cfg.enable_cache_model) {
        memcpy(r->ram + off, data, len);
        return;
    }

    /* Non-coherent write lands in agent's private 64B cache line. */
    size_t line_idx = off / CAUSIM_CACHELINE_SIZE;
    size_t line_off = off % CAUSIM_CACHELINE_SIZE;
    causim_cacheline_t *cl = &r->caches[agent][line_idx];

    if (!cl->valid) {
        size_t line_start = line_idx * CAUSIM_CACHELINE_SIZE;
        size_t copy_len = CAUSIM_CACHELINE_SIZE;
        if (line_start + copy_len > r->size) {
            copy_len = r->size - line_start;
        }
        memset(cl->data, 0, sizeof(cl->data));
        memcpy(cl->data, r->ram + line_start, copy_len);
        cl->valid = true;
    }

    memcpy(cl->data + line_off, data, len);
    cl->dirty = true;
    for (size_t i = 0; i < len; ++i) {
        cl->dirty_mask |= (1ULL << (line_off + i));
    }

    if (bus->sim->cfg.detect_false_sharing) {
        for (causim_agent_id_t other = 0; other < CAUSIM_MAX_AGENTS; ++other) {
            if (other == agent) {
                continue;
            }
            if (r->caches[other] && r->caches[other][line_idx].dirty) {
                causim_sim_fail(bus->sim, CAUSIM_ERR_CACHE_CONFLICT,
                               "False sharing / dirty cacheline conflict at 0x%llx "
                               "(region=%s, line=%zu, agents=%u & %u)",
                               (unsigned long long)addr, r->name, line_idx,
                               agent, other);
                return;
            }
        }
    }
}

static bool ranges_overlap(uint64_t a0, size_t l0, uint64_t a1, size_t l1) {
    return (a0 < a1 + l1) && (a1 < a0 + l0);
}

static void drain_store_entry(causim_vbus_t *bus, causim_agent_id_t agent, size_t idx) {
    causim_agent_storebuf_t *sb = &bus->storebuf[agent];
    if (idx >= sb->count) {
        return;
    }

    /* Preserve per-location program order: if an older entry overlaps the same address,
     * drain the oldest overlapping entry first. */
    for (size_t j = 0; j < idx; ++j) {
        if (ranges_overlap(sb->entries[j].addr, sb->entries[j].len,
                           sb->entries[idx].addr, sb->entries[idx].len)) {
            idx = j;
            break;
        }
    }

    causim_store_entry_t e = sb->entries[idx];
    for (size_t k = idx + 1U; k < sb->count; ++k) {
        sb->entries[k - 1U] = sb->entries[k];
    }
    sb->count--;

    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_SHM_DRAIN,
                       agent, bus->sim->current_fiber,
                       e.addr, e.len, (uint32_t)e.seq, "drain");

    commit_chunk_to_cache_or_ram(bus, agent, e.region_idx, e.addr, e.data, e.len);
}

static void drain_all_stores(causim_vbus_t *bus, causim_agent_id_t agent) {
    causim_agent_storebuf_t *sb = &bus->storebuf[agent];
    while (sb->count > 0U && !bus->sim->failed) {
        drain_store_entry(bus, agent, 0U);
    }
}

uint32_t causim_vbus_mmio_read32(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr) {
    if (!bus || agent >= CAUSIM_MAX_AGENTS) {
        return 0U;
    }
    causim_mmio_region_t *r = find_mmio(bus, addr, 4U);
    if (!r) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                       "MMIO read32 out of bounds at 0x%llx", (unsigned long long)addr);
        return 0U;
    }
    uint64_t off = addr - r->base_addr;
    uint32_t val = r->read_cb ? r->read_cb(bus->sim, off, r->ctx) : 0U;

    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_MMIO_RD,
                       agent, bus->sim->current_fiber, addr, val, 4U, r->name);
    causim_sim_chaos_point(bus->sim, "mmio_rd");
    return val;
}

void causim_vbus_mmio_write32(causim_vbus_t *bus, causim_agent_id_t agent,
                             uint64_t addr, uint32_t val) {
    if (!bus || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    causim_mmio_region_t *r = find_mmio(bus, addr, 4U);
    if (!r) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                       "MMIO write32 out of bounds at 0x%llx", (unsigned long long)addr);
        return;
    }
    uint64_t off = addr - r->base_addr;

    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_MMIO_WR,
                       agent, bus->sim->current_fiber, addr, val, 4U, r->name);

    /* Intentionally DO NOT drain agent's SHM store buffer on MMIO write:
     * on weakly-ordered architectures (ARM64/RISC-V), MMIO doorbell writes can
     * reach the device before un-barriered RAM stores become globally visible! */
    if (r->write_cb) {
        r->write_cb(bus->sim, off, val, r->ctx);
    }

    causim_sim_chaos_point(bus->sim, "mmio_wr");
}

uint8_t causim_vbus_mmio_read8(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr) {
    uint64_t aligned = addr & ~3ULL;
    uint32_t shift = (uint32_t)((addr & 3ULL) * 8U);
    return (uint8_t)((causim_vbus_mmio_read32(bus, agent, aligned) >> shift) & 0xFFU);
}

uint16_t causim_vbus_mmio_read16(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr) {
    uint64_t aligned = addr & ~3ULL;
    uint32_t shift = (uint32_t)((addr & 2ULL) * 8U);
    return (uint16_t)((causim_vbus_mmio_read32(bus, agent, aligned) >> shift) & 0xFFFFU);
}

uint64_t causim_vbus_mmio_read64(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr) {
    uint64_t lo = causim_vbus_mmio_read32(bus, agent, addr);
    uint64_t hi = causim_vbus_mmio_read32(bus, agent, addr + 4U);
    return lo | (hi << 32);
}

void causim_vbus_mmio_write8(causim_vbus_t *bus, causim_agent_id_t agent,
                             uint64_t addr, uint8_t val) {
    uint64_t aligned = addr & ~3ULL;
    uint32_t shift = (uint32_t)((addr & 3ULL) * 8U);
    causim_mmio_region_t *r = find_mmio(bus, aligned, 4U);
    if (!r) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                        "MMIO write8 out of bounds at 0x%llx", (unsigned long long)addr);
        return;
    }
    uint32_t cur = r->read_cb ? r->read_cb(bus->sim, aligned - r->base_addr, r->ctx) : 0U;
    uint32_t next = (cur & ~(0xFFU << shift)) | ((uint32_t)val << shift);
    causim_vbus_mmio_write32(bus, agent, aligned, next);
}

void causim_vbus_mmio_write16(causim_vbus_t *bus, causim_agent_id_t agent,
                              uint64_t addr, uint16_t val) {
    uint64_t aligned = addr & ~3ULL;
    uint32_t shift = (uint32_t)((addr & 2ULL) * 8U);
    causim_mmio_region_t *r = find_mmio(bus, aligned, 4U);
    if (!r) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                        "MMIO write16 out of bounds at 0x%llx", (unsigned long long)addr);
        return;
    }
    uint32_t cur = r->read_cb ? r->read_cb(bus->sim, aligned - r->base_addr, r->ctx) : 0U;
    uint32_t next = (cur & ~(0xFFFFU << shift)) | ((uint32_t)val << shift);
    causim_vbus_mmio_write32(bus, agent, aligned, next);
}

void causim_vbus_mmio_write64(causim_vbus_t *bus, causim_agent_id_t agent,
                              uint64_t addr, uint64_t val) {
    causim_vbus_mmio_write32(bus, agent, addr, (uint32_t)(val & 0xFFFFFFFFULL));
    causim_vbus_mmio_write32(bus, agent, addr + 4U, (uint32_t)(val >> 32));
}

void *causim_vbus_shm_host_ptr(causim_vbus_t *bus, uint64_t addr, size_t len) {
    if (!bus || len == 0U) {
        return NULL;
    }
    int ridx = find_shm_idx(bus, addr, len);
    if (ridx < 0) {
        return NULL;
    }
    causim_shm_region_t *r = &bus->shm[ridx];
    size_t off = (size_t)(addr - r->base_addr);
    return (void *)(r->ram + off);
}

void causim_vbus_shm_write(causim_vbus_t *bus, causim_agent_id_t agent,
                          uint64_t addr, const void *src, size_t len) {
    if (!bus || !src || len == 0U || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    int ridx = find_shm_idx(bus, addr, len);
    if (ridx < 0) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                       "SHM write out of bounds at 0x%llx (len=%zu)",
                       (unsigned long long)addr, len);
        return;
    }

    const causim_shm_region_t *r = &bus->shm[ridx];
    const uint8_t *bytes = (const uint8_t *)src;
    uint64_t val_preview = 0U;
    size_t prev_len = len < sizeof(val_preview) ? len : sizeof(val_preview);
    memcpy(&val_preview, bytes, prev_len);

    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_SHM_WR,
                       agent, bus->sim->current_fiber,
                       addr, val_preview, (uint32_t)len, r->name);

    size_t done = 0U;
    while (done < len && !bus->sim->failed) {
        uint64_t cur_addr = addr + done;
        size_t off_in_region = (size_t)(cur_addr - r->base_addr);
        size_t line_rem = CAUSIM_CACHELINE_SIZE - (off_in_region % CAUSIM_CACHELINE_SIZE);
        size_t chunk = (len - done < line_rem) ? (len - done) : line_rem;

        if (bus->sim->cfg.enable_store_buffer) {
            causim_agent_storebuf_t *sb = &bus->storebuf[agent];
            if (sb->count >= CAUSIM_MAX_STORE_BUF) {
                drain_store_entry(bus, agent, 0U);
            }
            causim_store_entry_t *e = &sb->entries[sb->count++];
            e->region_idx = (uint32_t)ridx;
            e->addr = cur_addr;
            e->len = (uint16_t)chunk;
            e->seq = bus->next_store_seq++;
            memcpy(e->data, bytes + done, chunk);
        } else {
            commit_chunk_to_cache_or_ram(bus, agent, (uint32_t)ridx, cur_addr,
                                         bytes + done, chunk);
        }
        done += chunk;
    }

    causim_sim_chaos_point(bus->sim, "shm_wr");
}

void causim_vbus_shm_read(causim_vbus_t *bus, causim_agent_id_t agent,
                         uint64_t addr, void *dst, size_t len) {
    if (!bus || !dst || len == 0U || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    int ridx = find_shm_idx(bus, addr, len);
    if (ridx < 0) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                       "SHM read out of bounds at 0x%llx (len=%zu)",
                       (unsigned long long)addr, len);
        return;
    }

    causim_shm_region_t *r = &bus->shm[ridx];
    uint8_t *out = (uint8_t *)dst;

    /* Step 1: Read from agent's cache (if non-coherent) or global RAM. */
    size_t done = 0U;
    while (done < len) {
        uint64_t cur_addr = addr + done;
        size_t off = (size_t)(cur_addr - r->base_addr);
        size_t line_idx = off / CAUSIM_CACHELINE_SIZE;
        size_t line_off = off % CAUSIM_CACHELINE_SIZE;
        size_t chunk = CAUSIM_CACHELINE_SIZE - line_off;
        if (chunk > len - done) {
            chunk = len - done;
        }

        if (r->coherent || !bus->sim->cfg.enable_cache_model) {
            memcpy(out + done, r->ram + off, chunk);
        } else {
            causim_cacheline_t *cl = &r->caches[agent][line_idx];
            if (!cl->valid) {
                size_t line_start = line_idx * CAUSIM_CACHELINE_SIZE;
                size_t copy_len = CAUSIM_CACHELINE_SIZE;
                if (line_start + copy_len > r->size) {
                    copy_len = r->size - line_start;
                }
                memset(cl->data, 0, sizeof(cl->data));
                memcpy(cl->data, r->ram + line_start, copy_len);
                cl->valid = true;
            }
            memcpy(out + done, cl->data + line_off, chunk);
        }
        done += chunk;
    }

    /* Step 2: Store-buffer forwarding for the same agent (in program order). */
    if (bus->sim->cfg.enable_store_buffer) {
        const causim_agent_storebuf_t *sb = &bus->storebuf[agent];
        for (size_t i = 0; i < sb->count; ++i) {
            const causim_store_entry_t *e = &sb->entries[i];
            if (!ranges_overlap(addr, len, e->addr, e->len)) {
                continue;
            }
            uint64_t ov_start = (addr > e->addr) ? addr : e->addr;
            uint64_t ov_end = ((addr + len) < (e->addr + e->len))
                                  ? (addr + len)
                                  : (e->addr + e->len);
            size_t ov_len = (size_t)(ov_end - ov_start);
            memcpy(out + (size_t)(ov_start - addr),
                   e->data + (size_t)(ov_start - e->addr),
                   ov_len);
        }
    }

    uint64_t val_preview = 0U;
    size_t prev_len = len < sizeof(val_preview) ? len : sizeof(val_preview);
    memcpy(&val_preview, out, prev_len);

    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_SHM_RD,
                       agent, bus->sim->current_fiber,
                       addr, val_preview, (uint32_t)len, r->name);

    causim_sim_chaos_point(bus->sim, "shm_rd");
}

void causim_vbus_shm_write32(causim_vbus_t *bus, causim_agent_id_t agent,
                            uint64_t addr, uint32_t val) {
    causim_vbus_shm_write(bus, agent, addr, &val, sizeof(val));
}

uint32_t causim_vbus_shm_read32(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr) {
    uint32_t val = 0U;
    causim_vbus_shm_read(bus, agent, addr, &val, sizeof(val));
    return val;
}

void causim_vbus_wmb(causim_vbus_t *bus, causim_agent_id_t agent) {
    if (!bus || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_BARRIER_WMB,
                       agent, bus->sim->current_fiber, 0U,
                       bus->storebuf[agent].count, 0U, "wmb");
    drain_all_stores(bus, agent);
    causim_sim_chaos_point(bus->sim, "wmb");
}

void causim_vbus_rmb(causim_vbus_t *bus, causim_agent_id_t agent) {
    if (!bus || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_BARRIER_RMB,
                       agent, bus->sim->current_fiber, 0U, 0U, 0U, "rmb");
    causim_sim_chaos_point(bus->sim, "rmb");
}

void causim_vbus_mb(causim_vbus_t *bus, causim_agent_id_t agent) {
    causim_vbus_wmb(bus, agent);
    causim_vbus_rmb(bus, agent);
}

void causim_vbus_dma_flush(causim_vbus_t *bus, causim_agent_id_t agent,
                          uint64_t addr, size_t len) {
    if (!bus || len == 0U || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    int ridx = find_shm_idx(bus, addr, len);
    if (ridx < 0) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                       "dma_flush out of bounds at 0x%llx (len=%zu)",
                       (unsigned long long)addr, len);
        return;
    }

    causim_shm_region_t *r = &bus->shm[ridx];
    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_DMA_FLUSH,
                       agent, bus->sim->current_fiber, addr, len, 0U, r->name);

    /* Ensure buffered stores reach the cache before flushing cache to RAM. */
    drain_all_stores(bus, agent);
    if (bus->sim->failed || r->coherent || !bus->sim->cfg.enable_cache_model) {
        return;
    }

    size_t off_start = (size_t)(addr - r->base_addr);
    size_t off_end = off_start + len;
    size_t line_first = off_start / CAUSIM_CACHELINE_SIZE;
    size_t line_last = (off_end - 1U) / CAUSIM_CACHELINE_SIZE;

    for (size_t li = line_first; li <= line_last; ++li) {
        causim_cacheline_t *cl = &r->caches[agent][li];
        if (!cl->dirty) {
            continue;
        }
        size_t line_start = li * CAUSIM_CACHELINE_SIZE;
        size_t copy_len = CAUSIM_CACHELINE_SIZE;
        if (line_start + copy_len > r->size) {
            copy_len = r->size - line_start;
        }
        memcpy(r->ram + line_start, cl->data, copy_len);
        cl->dirty = false;
        cl->dirty_mask = 0U;
    }

    causim_sim_chaos_point(bus->sim, "dma_flush");
}

void causim_vbus_dma_inv(causim_vbus_t *bus, causim_agent_id_t agent,
                        uint64_t addr, size_t len) {
    if (!bus || len == 0U || agent >= CAUSIM_MAX_AGENTS) {
        return;
    }
    int ridx = find_shm_idx(bus, addr, len);
    if (ridx < 0) {
        causim_sim_fail(bus->sim, CAUSIM_ERR_BOUNDS,
                       "dma_inv out of bounds at 0x%llx (len=%zu)",
                       (unsigned long long)addr, len);
        return;
    }

    causim_shm_region_t *r = &bus->shm[ridx];
    causim_trace_record(&bus->sim->trace, CAUSIM_TRACE_DMA_INV,
                       agent, bus->sim->current_fiber, addr, len, 0U, r->name);

    if (r->coherent || !bus->sim->cfg.enable_cache_model) {
        return;
    }

    size_t off_start = (size_t)(addr - r->base_addr);
    size_t off_end = off_start + len;
    size_t line_first = off_start / CAUSIM_CACHELINE_SIZE;
    size_t line_last = (off_end - 1U) / CAUSIM_CACHELINE_SIZE;

    for (size_t li = line_first; li <= line_last; ++li) {
        causim_cacheline_t *cl = &r->caches[agent][li];
        cl->valid = false;
        cl->dirty = false;
        cl->dirty_mask = 0U;
    }

    causim_sim_chaos_point(bus->sim, "dma_inv");
}

int causim_vbus_peek_ram(const causim_vbus_t *bus, uint64_t addr, void *dst, size_t len) {
    if (!bus || !dst || len == 0U) {
        return CAUSIM_ERR_INVALID_ARG;
    }
    int ridx = find_shm_idx(bus, addr, len);
    if (ridx < 0) {
        return CAUSIM_ERR_BOUNDS;
    }
    const causim_shm_region_t *r = &bus->shm[ridx];
    size_t off = (size_t)(addr - r->base_addr);
    memcpy(dst, r->ram + off, len);
    return CAUSIM_OK;
}

void causim_vbus_chaos_tick(causim_vbus_t *bus) {
    if (!bus || !bus->sim->cfg.enable_store_buffer) {
        return;
    }
    causim_prng_t *rng = &bus->sim->prng;

    for (causim_agent_id_t a = 0; a < CAUSIM_MAX_AGENTS; ++a) {
        causim_agent_storebuf_t *sb = &bus->storebuf[a];
        if (sb->count == 0U) {
            continue;
        }
        if (!causim_prng_chance_ppm(rng, bus->sim->cfg.store_drain_prob_ppm)) {
            continue;
        }

        size_t idx = 0U;
        if (sb->count > 1U &&
            causim_prng_chance_ppm(rng, bus->sim->cfg.store_reorder_prob_ppm)) {
            idx = (size_t)causim_prng_range(rng, sb->count);
        }
        drain_store_entry(bus, a, idx);
        if (bus->sim->failed) {
            return;
        }
    }
}
