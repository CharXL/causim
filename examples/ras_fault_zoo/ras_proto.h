#ifndef RAS_PROTO_H
#define RAS_PROTO_H

#include "detbus/detbus.h"

#define RAS_MMIO_BASE       0x00004000ULL
#define RAS_MMIO_SIZE       0x00001000ULL
#define RAS_ERR_RING_BASE   0x30000000ULL
#define RAS_ERR_RING_SLOTS  8U
#define RAS_ERR_RING_MASK   (RAS_ERR_RING_SLOTS - 1U)
#define RAS_ERR_SLOT_STRIDE 64U

#define RAS_REG_ERR_TAIL    0x00U
#define RAS_REG_ERR_HEAD    0x04U
#define RAS_REG_CMD_RESET   0x08U
#define RAS_REG_IRQ_STATUS  0x0CU
#define RAS_REG_IRQ_ACK     0x10U

#define RAS_IRQ_VEC         1U

typedef enum ras_bug_mode {
    RAS_MODE_CLEAN = 0,
    RAS_MODE_BUG1_POISON_SDC,
    RAS_MODE_BUG2_CE_STORM_DROP_UE,
    RAS_MODE_BUG3_CASCADE_RESET_FSM,
    RAS_MODE_BUG4_CONTAINMENT_BREACH
} ras_bug_mode_t;

typedef enum ras_err_sev {
    RAS_SEV_NONE = 0,
    RAS_SEV_CE = 1,
    RAS_SEV_UE_POISON = 2,
    RAS_SEV_PCI_AER = 3
} ras_err_sev_t;

typedef enum ras_fsm_state {
    RAS_FSM_NORMAL = 0,
    RAS_FSM_CONTAINING = 1,
    RAS_FSM_RESETTING = 2
} ras_fsm_state_t;

typedef struct ras_err_record {
    uint32_t magic;
    uint32_t seq;
    uint32_t severity;
    uint32_t src_agent;
    uint64_t flow_id;
    uint32_t count; /* Coalesced CE count */
    uint8_t  pad[RAS_ERR_SLOT_STRIDE - 28U];
} ras_err_record_t;

#define RAS_ERR_MAGIC 0xDA5E0001U

const char *ras_bug_mode_name(ras_bug_mode_t mode);

detbus_run_result_t ras_zoo_run(uint64_t seed, ras_bug_mode_t mode,
                                const char *perfetto_json_path);

#endif /* RAS_PROTO_H */
