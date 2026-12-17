#ifndef ZEPHYR_INCLUDE_DEVICETREE_H_
#define ZEPHYR_INCLUDE_DEVICETREE_H_

/*
 * Lightweight Devicetree macro shim for deterministic host simulation.
 * Board/test harnesses can provide concrete addresses and IRQs by defining:
 *   DETBUS_DT_COMPAT_<compat>_NUM_OKAY
 *   DETBUS_DT_COMPAT_<compat>_INST_<inst>_REG_<idx>
 *   DETBUS_DT_COMPAT_<compat>_INST_<inst>_IRQN
 *   DETBUS_DT_NODE_<label>_EXISTS
 *   DETBUS_DT_NODE_<label>_REG_ADDR
 * via a forced-include header (-include detbus_board_dt.h) with 0 changes to firmware source.
 */

#define DETBUS_CAT2_IMPL(a, b)           a##b
#define DETBUS_CAT2(a, b)                DETBUS_CAT2_IMPL(a, b)
#define DETBUS_CAT4_IMPL(a, b, c, d)     a##b##c##d
#define DETBUS_CAT4(a, b, c, d)          DETBUS_CAT4_IMPL(a, b, c, d)
#define DETBUS_CAT6_IMPL(a, b, c, d, e, f) a##b##c##d##e##f
#define DETBUS_CAT6(a, b, c, d, e, f)    DETBUS_CAT6_IMPL(a, b, c, d, e, f)

#define DT_NUM_INST_STATUS_OKAY(compat) \
    DETBUS_CAT4(DETBUS_DT_COMPAT_, compat, _NUM_OKAY, )

#define DT_INST_REG_ADDR_BY_IDX(inst, idx) \
    DETBUS_CAT6(DETBUS_DT_COMPAT_, DT_DRV_COMPAT, _INST_, inst, _REG_, idx)

#define DT_INST_REG_ADDR(inst) DT_INST_REG_ADDR_BY_IDX(inst, 0)

#define DT_INST_IRQN(inst) \
    DETBUS_CAT4(DETBUS_DT_COMPAT_, DT_DRV_COMPAT, _INST_, inst##_IRQN)

#define DT_INST_IRQ(inst, cell) (0U)

#define DT_NODELABEL(label) label
#define DT_NODE_EXISTS(node) DETBUS_CAT4(DETBUS_DT_NODE_, node, _EXISTS, )
#define DT_REG_ADDR(node)    DETBUS_CAT4(DETBUS_DT_NODE_, node, _REG_ADDR, )

#endif /* ZEPHYR_INCLUDE_DEVICETREE_H_ */
