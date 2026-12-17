#ifndef DEMO_ZEPHYR_MBOX_FW_H
#define DEMO_ZEPHYR_MBOX_FW_H

#include <stdint.h>

/* Example virtual mailbox register window (MT_DEVICE_nGnRnE) */
#define DEMO_MBOX_REG_BASE      0x40000000ULL
#define DEMO_MBOX_REG_SIZE      0x00001000ULL
#define DEMO_MBOX_REG_RX_DB     0x00U  /* Host -> Device Doorbell */
#define DEMO_MBOX_REG_TX_DB     0x04U  /* Device -> Host Doorbell */
#define DEMO_MBOX_REG_IRQ_STAT  0x08U
#define DEMO_MBOX_REG_IRQ_CLR   0x0CU
#define DEMO_MBOX_IRQ_RX_VEC    2U

/* Example shared memory ring (MT_NORMAL_NC: normal non-cacheable C struct access) */
#define DEMO_MBOX_SHM_BASE      0x50000000ULL
#define DEMO_MBOX_RING_LEN      8U
#define DEMO_MBOX_RING_MASK     (DEMO_MBOX_RING_LEN - 1U)

typedef struct demo_mbox_msg {
    uint32_t seq;
    uint32_t opcode;
    uint32_t arg;
    uint32_t result;
} demo_mbox_msg_t;

typedef struct demo_mbox_shm {
    volatile uint32_t req_tail;
    volatile uint32_t req_head;
    volatile uint32_t rsp_tail;
    volatile uint32_t rsp_head;
    demo_mbox_msg_t   req[DEMO_MBOX_RING_LEN];
    demo_mbox_msg_t   rsp[DEMO_MBOX_RING_LEN];
} demo_mbox_shm_t;

/* Sample Zephyr firmware entry point (zero detbus dependency). */
int demo_mbox_fw_init(uintptr_t reg_base, demo_mbox_shm_t *shm);

#endif /* DEMO_ZEPHYR_MBOX_FW_H */
