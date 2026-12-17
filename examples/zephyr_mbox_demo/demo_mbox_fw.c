/*
 * Sample Zephyr RTOS mailbox firmware example.
 * ZERO mentions of detbus — uses only standard Zephyr APIs:
 *   - sys_read32 / sys_write32 (ARM64 MT_DEVICE_nGnRnE)
 *   - Normal C struct pointers + barrier_dmem_fence_full() (MT_NORMAL_NC SHM)
 *   - IRQ_CONNECT, k_sem, k_thread_create, LOG_INF
 */
#include "demo_mbox_fw.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/sys_io.h>

LOG_MODULE_REGISTER(demo_mbox_fw, LOG_LEVEL_INF);

static uintptr_t        g_reg_base;
static demo_mbox_shm_t *g_shm;
static struct k_sem     g_rx_sem;
static struct k_thread  g_fw_thread;
static K_THREAD_STACK_DEFINE(g_fw_stack, 65536);

static void demo_mbox_rx_isr(const void *arg) {
    ARG_UNUSED(arg);
    uint32_t st = sys_read32(g_reg_base + DEMO_MBOX_REG_IRQ_STAT);
    if (st & BIT(0)) {
        sys_write32(BIT(0), g_reg_base + DEMO_MBOX_REG_IRQ_CLR);
        k_sem_give(&g_rx_sem);
    }
}

static void demo_mbox_worker_thread(void *p1, void *p2, void *p3) {
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    for (;;) {
        /* Wait for Host RX Doorbell IRQ (or poll fallback every 500 us). */
        (void)k_sem_take(&g_rx_sem, K_USEC(500));

        barrier_dmem_fence_full();
        while (g_shm->req_head != g_shm->req_tail) {
            uint32_t rslot = g_shm->req_head & DEMO_MBOX_RING_MASK;
            demo_mbox_msg_t req = g_shm->req[rslot];

            uint32_t wslot = g_shm->rsp_tail & DEMO_MBOX_RING_MASK;
            g_shm->rsp[wslot].seq = req.seq;
            g_shm->rsp[wslot].opcode = req.opcode;
            g_shm->rsp[wslot].arg = req.arg;
            g_shm->rsp[wslot].result = (req.arg ^ 0x5A5AA5A5U) + req.opcode;

            /* Ensure MT_NORMAL_NC response payload is globally visible before tail update. */
            barrier_dmem_fence_full();
            g_shm->req_head = g_shm->req_head + 1U;
            g_shm->rsp_tail = g_shm->rsp_tail + 1U;

            LOG_INF("mbox processed seq=%u", req.seq);

            /* sys_write32 on ARM64 issues dmb sy before MMIO doorbell write. */
            sys_write32(g_shm->rsp_tail, g_reg_base + DEMO_MBOX_REG_TX_DB);
        }
    }
}

int demo_mbox_fw_init(uintptr_t reg_base, demo_mbox_shm_t *shm) {
    g_reg_base = reg_base;
    g_shm = shm;

    k_sem_init(&g_rx_sem, 0U, 64U);
    IRQ_CONNECT(DEMO_MBOX_IRQ_RX_VEC, 0, demo_mbox_rx_isr, NULL, 0);
    irq_enable(DEMO_MBOX_IRQ_RX_VEC);

    k_thread_create(&g_fw_thread, g_fw_stack, K_THREAD_STACK_SIZEOF(g_fw_stack),
                    demo_mbox_worker_thread, NULL, NULL, NULL, 0, 0, K_NO_WAIT);
    return 0;
}
