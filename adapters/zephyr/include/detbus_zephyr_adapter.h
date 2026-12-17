#ifndef DETBUS_ZEPHYR_ADAPTER_H
#define DETBUS_ZEPHYR_ADAPTER_H

#include "detbus/detbus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bind the active detbus simulation instance and default Zephyr firmware agent ID.
 * Call once before detbus_sim_run() (and detbus_zephyr_unbind() after). */
void detbus_zephyr_bind(detbus_sim_t *sim, detbus_agent_id_t fw_agent);
void detbus_zephyr_unbind(void);

detbus_sim_t     *detbus_zephyr_sim(void);
detbus_agent_id_t detbus_zephyr_agent(void);

/* Configure whether sys_write/sys_read enforce ARM64 sys_io.h dmb sy semantics
 * (default: true, matching zephyr/include/zephyr/arch/arm64/sys_io.h). */
void detbus_zephyr_set_arm64_io_barriers(bool enable);

void detbus_zephyr_log(int level, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_ZEPHYR_ADAPTER_H */
