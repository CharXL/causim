#ifndef ZEPHYR_INCLUDE_SYS_SYS_IO_H_
#define ZEPHYR_INCLUDE_SYS_SYS_IO_H_

#include <stdint.h>

typedef uintptr_t mem_addr_t;

/* Faithful ARM64 Zephyr sys_io.h semantics:
 *   sys_write{8,16,32,64}: dmb sy BEFORE MMIO write (flushes prior SHM/DMA stores before doorbell)
 *   sys_read{8,16,32,64}:  MMIO read BEFORE dmb sy (prevents subsequent SHM reads overtaking status)
 */
uint8_t  sys_read8(mem_addr_t addr);
uint16_t sys_read16(mem_addr_t addr);
uint32_t sys_read32(mem_addr_t addr);
uint64_t sys_read64(mem_addr_t addr);

void sys_write8(uint8_t data, mem_addr_t addr);
void sys_write16(uint16_t data, mem_addr_t addr);
void sys_write32(uint32_t data, mem_addr_t addr);
void sys_write64(uint64_t data, mem_addr_t addr);

static inline void sys_set_bits(mem_addr_t addr, unsigned int mask) {
    sys_write32(sys_read32(addr) | (uint32_t)mask, addr);
}

static inline void sys_clear_bits(mem_addr_t addr, unsigned int mask) {
    sys_write32(sys_read32(addr) & ~(uint32_t)mask, addr);
}

static inline void sys_set_bit(mem_addr_t addr, unsigned int bit) {
    sys_set_bits(addr, 1U << bit);
}

static inline void sys_clear_bit(mem_addr_t addr, unsigned int bit) {
    sys_clear_bits(addr, 1U << bit);
}

static inline int sys_test_bit(mem_addr_t addr, unsigned int bit) {
    return (sys_read32(addr) & (1U << bit)) != 0U ? 1 : 0;
}

#endif /* ZEPHYR_INCLUDE_SYS_SYS_IO_H_ */
