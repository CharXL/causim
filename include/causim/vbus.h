#ifndef CAUSIM_VBUS_H
#define CAUSIM_VBUS_H

#include "causim/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t (*causim_mmio_read_fn)(causim_sim_t *sim, uint64_t offset, void *ctx);
typedef void (*causim_mmio_write_fn)(causim_sim_t *sim, uint64_t offset, uint32_t val, void *ctx);

/* Register a virtual MMIO BAR region. */
int causim_vbus_register_mmio(causim_vbus_t *bus, const char *name,
                             uint64_t base_addr, uint64_t size,
                             causim_mmio_read_fn read_cb,
                             causim_mmio_write_fn write_cb,
                             void *ctx);

/* Register a shared memory / DMA region.
 * coherent == false enables per-agent 64B cache modeling (requires dma_flush / dma_inv). */
int causim_vbus_register_shm(causim_vbus_t *bus, const char *name,
                            uint64_t base_addr, size_t size, bool coherent);

/* MMIO 8/16/32/64-bit read/write with deterministic trace and chaos scheduling point. */
uint8_t  causim_vbus_mmio_read8(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr);
uint16_t causim_vbus_mmio_read16(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr);
uint32_t causim_vbus_mmio_read32(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr);
uint64_t causim_vbus_mmio_read64(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr);

void     causim_vbus_mmio_write8(causim_vbus_t *bus, causim_agent_id_t agent,
                                 uint64_t addr, uint8_t val);
void     causim_vbus_mmio_write16(causim_vbus_t *bus, causim_agent_id_t agent,
                                  uint64_t addr, uint16_t val);
void     causim_vbus_mmio_write32(causim_vbus_t *bus, causim_agent_id_t agent,
                                  uint64_t addr, uint32_t val);
void     causim_vbus_mmio_write64(causim_vbus_t *bus, causim_agent_id_t agent,
                                  uint64_t addr, uint64_t val);

/* Obtain host backing RAM pointer for a registered SHM region (for 0-modification
 * firmware using ordinary C struct pointers over MT_NORMAL_NC shared memory). */
void    *causim_vbus_shm_host_ptr(causim_vbus_t *bus, uint64_t addr, size_t len);

/* Shared memory read/write routed through per-agent Store Buffer & Non-Coherent Cache. */
void causim_vbus_shm_write(causim_vbus_t *bus, causim_agent_id_t agent,
                          uint64_t addr, const void *src, size_t len);
void causim_vbus_shm_read(causim_vbus_t *bus, causim_agent_id_t agent,
                         uint64_t addr, void *dst, size_t len);

/* Convenience typed helpers. */
void     causim_vbus_shm_write32(causim_vbus_t *bus, causim_agent_id_t agent,
                                uint64_t addr, uint32_t val);
uint32_t causim_vbus_shm_read32(causim_vbus_t *bus, causim_agent_id_t agent, uint64_t addr);

/* Memory barriers.
 * wmb(): drains agent's pending store buffer in program order.
 * rmb(): marks read-ordering point and introduces deterministic chaos opportunity.
 * mb():  full barrier (wmb + rmb). */
void causim_vbus_wmb(causim_vbus_t *bus, causim_agent_id_t agent);
void causim_vbus_rmb(causim_vbus_t *bus, causim_agent_id_t agent);
void causim_vbus_mb(causim_vbus_t *bus, causim_agent_id_t agent);

/* Explicit DMA cache maintenance for non-coherent regions.
 * dma_flush(): writes dirty cache lines for [addr, addr+len) back to global RAM.
 * dma_inv():   invalidates cached copies for [addr, addr+len) so next read fetches global RAM. */
void causim_vbus_dma_flush(causim_vbus_t *bus, causim_agent_id_t agent,
                          uint64_t addr, size_t len);
void causim_vbus_dma_inv(causim_vbus_t *bus, causim_agent_id_t agent,
                        uint64_t addr, size_t len);

/* Directly inspect backing global RAM (for invariant checkers only, bypasses caches/buffers). */
int causim_vbus_peek_ram(const causim_vbus_t *bus, uint64_t addr, void *dst, size_t len);

/* Chaos helper invoked by scheduler to randomly drain/reorder pending stores. */
void causim_vbus_chaos_tick(causim_vbus_t *bus);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_VBUS_H */
