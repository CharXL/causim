#ifndef ZEPHYR_INCLUDE_DEVICE_H_
#define ZEPHYR_INCLUDE_DEVICE_H_

#include <stdbool.h>
#include <stddef.h>
#include <zephyr/toolchain.h>

struct device {
    const char *name;
    const void *config;
    void       *data;
    const void *api;
};

typedef int (*detbus_zephyr_dev_init_fn)(const struct device *dev);

void detbus_zephyr_register_device(const struct device *dev,
                                   detbus_zephyr_dev_init_fn init_fn);
const struct device *detbus_zephyr_find_device(const char *compat_name);
int  detbus_zephyr_init_devices(void);

static inline bool device_is_ready(const struct device *dev) {
    return dev != NULL;
}

#define DEVICE_API(type, name) const struct type##_driver_api name

#define DETBUS_STR_IMPL(x) #x
#define DETBUS_STR(x)      DETBUS_STR_IMPL(x)

#define DETBUS_DEV_SYM_IMPL(compat, inst) __detbus_dev_##compat##_##inst
#define DETBUS_DEV_SYM(compat, inst)      DETBUS_DEV_SYM_IMPL(compat, inst)
#define DETBUS_DEV_REG_IMPL(compat, inst) __detbus_reg_##compat##_##inst
#define DETBUS_DEV_REG(compat, inst)      DETBUS_DEV_REG_IMPL(compat, inst)

#define DEVICE_DT_INST_GET(inst) \
    detbus_zephyr_find_device(DETBUS_STR(DETBUS_DEV_SYM(DT_DRV_COMPAT, inst)))

#define DEVICE_DT_INST_DEFINE(inst, init_fn, pm, data_ptr, cfg_ptr, level, prio, api_ptr, ...) \
    const struct device DETBUS_DEV_SYM(DT_DRV_COMPAT, inst) = {                                \
        .name = DETBUS_STR(DETBUS_DEV_SYM(DT_DRV_COMPAT, inst)),                               \
        .config = (cfg_ptr),                                                                   \
        .data = (data_ptr),                                                                    \
        .api = (api_ptr),                                                                      \
    };                                                                                         \
    __attribute__((constructor))                                                               \
    static void DETBUS_DEV_REG(DT_DRV_COMPAT, inst)(void) {                                    \
        detbus_zephyr_register_device(&DETBUS_DEV_SYM(DT_DRV_COMPAT, inst), (init_fn));        \
    }

#endif /* ZEPHYR_INCLUDE_DEVICE_H_ */
