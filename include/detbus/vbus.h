#ifndef DETBUS_VBUS_H
#define DETBUS_VBUS_H

#include "detbus/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t (*detbus_mmio_read_fn)(detbus_sim_t *sim, uint64_t offset, void *ctx);
typedef void (*detbus_mmio_write_fn)(detbus_sim_t *sim, uint64_t offset, uint32_t val, void *ctx);

/* Register a virtual MMIO BAR region. */
int detbus_vbus_register_mmio(detbus_vbus_t *bus, const char *name,
                             uint64_t base_addr, uint64_t size,
                             detbus_mmio_read_fn read_cb,
                             detbus_mmio_write_fn write_cb,
                             void *ctx);

/* Register a shared memory / DMA region.
 * coherent == false enables per-agent 64B cache modeling (requires dma_flush / dma_inv). */
int detbus_vbus_register_shm(detbus_vbus_t *bus, const char *name,
                            uint64_t base_addr, size_t size, bool coherent);

/* MMIO 8/16/32/64-bit read/write with deterministic trace and chaos scheduling point. */
uint8_t  detbus_vbus_mmio_read8(detbus_vbus_t *bus, detbus_agent_id_t agent, uint64_t addr);
uint16_t detbus_vbus_mmio_read16(detbus_vbus_t *bus, detbus_agent_id_t agent, uint64_t addr);
uint32_t detbus_vbus_mmio_read32(detbus_vbus_t *bus, detbus_agent_id_t agent, uint64_t addr);
uint64_t detbus_vbus_mmio_read64(detbus_vbus_t *bus, detbus_agent_id_t agent, uint64_t addr);

void     detbus_vbus_mmio_write8(detbus_vbus_t *bus, detbus_agent_id_t agent,
                                 uint64_t addr, uint8_t val);
void     detbus_vbus_mmio_write16(detbus_vbus_t *bus, detbus_agent_id_t agent,
                                  uint64_t addr, uint16_t val);
void     detbus_vbus_mmio_write32(detbus_vbus_t *bus, detbus_agent_id_t agent,
                                  uint64_t addr, uint32_t val);
void     detbus_vbus_mmio_write64(detbus_vbus_t *bus, detbus_agent_id_t agent,
                                  uint64_t addr, uint64_t val);

/* Obtain host backing RAM pointer for a registered SHM region (for 0-modification
 * firmware using ordinary C struct pointers over MT_NORMAL_NC shared memory). */
void    *detbus_vbus_shm_host_ptr(detbus_vbus_t *bus, uint64_t addr, size_t len);

/* Shared memory read/write routed through per-agent Store Buffer & Non-Coherent Cache. */
void detbus_vbus_shm_write(detbus_vbus_t *bus, detbus_agent_id_t agent,
                          uint64_t addr, const void *src, size_t len);
void detbus_vbus_shm_read(detbus_vbus_t *bus, detbus_agent_id_t agent,
                         uint64_t addr, void *dst, size_t len);

/* Convenience typed helpers. */
void     detbus_vbus_shm_write32(detbus_vbus_t *bus, detbus_agent_id_t agent,
                                uint64_t addr, uint32_t val);
uint32_t detbus_vbus_shm_read32(detbus_vbus_t *bus, detbus_agent_id_t agent, uint64_t addr);

/* Memory barriers.
 * wmb(): drains agent's pending store buffer in program order.
 * rmb(): marks read-ordering point and introduces deterministic chaos opportunity.
 * mb():  full barrier (wmb + rmb). */
void detbus_vbus_wmb(detbus_vbus_t *bus, detbus_agent_id_t agent);
void detbus_vbus_rmb(detbus_vbus_t *bus, detbus_agent_id_t agent);
void detbus_vbus_mb(detbus_vbus_t *bus, detbus_agent_id_t agent);

/* Explicit DMA cache maintenance for non-coherent regions.
 * dma_flush(): writes dirty cache lines for [addr, addr+len) back to global RAM.
 * dma_inv():   invalidates cached copies for [addr, addr+len) so next read fetches global RAM. */
void detbus_vbus_dma_flush(detbus_vbus_t *bus, detbus_agent_id_t agent,
                          uint64_t addr, size_t len);
void detbus_vbus_dma_inv(detbus_vbus_t *bus, detbus_agent_id_t agent,
                        uint64_t addr, size_t len);

/* Directly inspect backing global RAM (for invariant checkers only, bypasses caches/buffers). */
int detbus_vbus_peek_ram(const detbus_vbus_t *bus, uint64_t addr, void *dst, size_t len);

/* Chaos helper invoked by scheduler to randomly drain/reorder pending stores. */
void detbus_vbus_chaos_tick(detbus_vbus_t *bus);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_VBUS_H */
