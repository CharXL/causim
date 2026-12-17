#ifndef ZEPHYR_INCLUDE_LOGGING_LOG_H_
#define ZEPHYR_INCLUDE_LOGGING_LOG_H_

#include "detbus_zephyr_adapter.h"

#define LOG_LEVEL_NONE 0
#define LOG_LEVEL_ERR  1
#define LOG_LEVEL_WRN  2
#define LOG_LEVEL_INF  3
#define LOG_LEVEL_DBG  4

#define LOG_MODULE_REGISTER(...)   typedef int detbus_log_mod_dummy_t
#define LOG_MODULE_DECLARE(...)    typedef int detbus_log_decl_dummy_t

#define LOG_ERR(...) detbus_zephyr_log(LOG_LEVEL_ERR, __VA_ARGS__)
#define LOG_WRN(...) detbus_zephyr_log(LOG_LEVEL_WRN, __VA_ARGS__)
#define LOG_INF(...) detbus_zephyr_log(LOG_LEVEL_INF, __VA_ARGS__)
#define LOG_DBG(...) detbus_zephyr_log(LOG_LEVEL_DBG, __VA_ARGS__)

#endif /* ZEPHYR_INCLUDE_LOGGING_LOG_H_ */
