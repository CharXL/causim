#ifndef RING_PROTO_H
#define RING_PROTO_H

#include "causim/causim.h"

/* Virtual Memory Map */
#define RING_MMIO_BASE   0x00001000ULL
#define RING_MMIO_SIZE   0x00001000ULL

#define RING_SQ_BASE     0x10000000ULL
#define RING_CQ_BASE     0x20000000ULL

/* MMIO Register Offsets */
#define REG_SQ_DOORBELL  0x00U
#define REG_CQ_TAIL      0x04U
#define REG_IRQ_STATUS   0x08U
#define REG_IRQ_ACK      0x0CU
#define REG_CTRL_RESET   0x10U
#define REG_DEV_STATUS   0x14U
#define REG_SQ_HEAD      0x18U

#define DEV_STATUS_READY     0x1U
#define DEV_STATUS_RESETTING 0x2U

#define IRQ_VEC_CQ       0U

/* Ring Geometry (power of 2, 64B cache-line aligned slots) */
#define RING_SIZE        8U
#define RING_MASK        (RING_SIZE - 1U)
#define RING_SLOT_STRIDE 64U

#define RING_DESC_MAGIC  0xD57C0DE1U
#define RING_CPL_MAGIC   0xD57C91E2U

typedef struct ring_sq_desc {
    uint32_t magic;
    uint32_t cmd_id;
    uint32_t epoch;
    uint32_t payload;
    uint32_t crc;
    uint8_t  pad[RING_SLOT_STRIDE - 20U];
} ring_sq_desc_t;

typedef struct ring_cq_entry {
    uint32_t magic;
    uint32_t cmd_id;
    uint32_t epoch;
    uint32_t result;
    uint32_t crc;
    uint8_t  pad[RING_SLOT_STRIDE - 20U];
} ring_cq_entry_t;

typedef enum ring_bug_mode {
    RING_MODE_CLEAN = 0,
    RING_MODE_BUG1_MISSING_WMB,
    RING_MODE_BUG2_MISSING_DMA_SYNC,
    RING_MODE_BUG3_RING_WRAP_RACE,
    RING_MODE_BUG4_LOST_IRQ_HANG,
    RING_MODE_BUG5_RESET_RACE
} ring_bug_mode_t;

typedef enum ring_dev_fsm_state {
    DEV_FSM_READY = 0,
    DEV_FSM_BUSY = 1,
    DEV_FSM_RESETTING = 2
} ring_dev_fsm_state_t;

typedef struct ring_zoo_ctx {
    ring_bug_mode_t mode;
    uint32_t        total_cmds;
    bool            enable_reset_test;

    /* Device-side state */
    uint32_t      fw_sq_head;
    uint32_t      fw_sq_doorbell;
    uint32_t      fw_cq_tail;
    uint32_t      fw_irq_status;
    uint32_t      fw_status;
    uint32_t      fw_epoch;
    bool          fw_reset_req;
    causim_event_t fw_wake_ev;
    int           dev_fsm_id;

    /* Host-side state */
    uint32_t      drv_sq_tail;
    uint32_t      drv_cq_head;
    uint32_t      drv_epoch;
    uint32_t      drv_submitted;
    uint32_t      drv_completed;
    uint32_t      drv_inflight_id[RING_SIZE];
    bool          drv_inflight_busy[RING_SIZE];
    bool          drv_quiesced;
    causim_event_t drv_cq_ev;
    causim_event_t drv_reset_done_ev;
} ring_zoo_ctx_t;

static inline uint32_t ring_calc_crc(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t x = a ^ (b * 0x9E3779B1U) ^ (c * 0x85EBCA77U) ^ (d * 0xC2B2AE3DU);
    x ^= x >> 16;
    x *= 0x7FEB352DU;
    x ^= x >> 15;
    return x;
}

const char *ring_bug_mode_name(ring_bug_mode_t mode);

/* Setup & run a single deterministic simulation for the chosen bug mode & seed. */
causim_run_result_t ring_zoo_run(uint64_t seed, ring_bug_mode_t mode,
                                const char *perfetto_json_path);

/* Internal entry points */
void ring_fw_register(causim_sim_t *sim, ring_zoo_ctx_t *ctx);
void ring_drv_register(causim_sim_t *sim, ring_zoo_ctx_t *ctx);

#endif /* RING_PROTO_H */
