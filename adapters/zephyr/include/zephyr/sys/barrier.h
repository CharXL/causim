#ifndef ZEPHYR_INCLUDE_SYS_BARRIER_H_
#define ZEPHYR_INCLUDE_SYS_BARRIER_H_

#include "detbus_zephyr_adapter.h"

static inline void barrier_dmem_fence_full(void) {
    detbus_sim_t *sim = detbus_zephyr_sim();
    if (sim) {
        detbus_vbus_mb(detbus_sim_vbus(sim), detbus_zephyr_agent());
    }
}

static inline void barrier_dsync_fence_full(void) {
    barrier_dmem_fence_full();
}

static inline void barrier_isync_fence_full(void) {
    detbus_sim_t *sim = detbus_zephyr_sim();
    if (sim) {
        detbus_sim_chaos_point(sim, "isb");
    }
}

#endif /* ZEPHYR_INCLUDE_SYS_BARRIER_H_ */
