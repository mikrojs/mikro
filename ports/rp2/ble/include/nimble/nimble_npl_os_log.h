/* NimBLE's log output on the Pico 2 W, in place of the FreeRTOS port's, which
 * prints every level. Debug and info lines are dropped; the rest go to UART0
 * with the SDK's other output. */
#ifndef _NIMBLE_NPL_OS_LOG_H_
#define _NIMBLE_NPL_OS_LOG_H_

#include <stdarg.h>
#include <stdio.h>

#define BLE_NPL_LOG_IMPL(lvl)                                                              \
    static inline void _BLE_NPL_LOG_CAT(BLE_NPL_LOG_MODULE,                                \
                                        _BLE_NPL_LOG_CAT(_, lvl))(const char* fmt, ...) { \
        if (MIK__BLE_NPL_LOG_LEVEL_##lvl < 2) return;                                     \
        va_list args;                                                                      \
        va_start(args, fmt);                                                               \
        vprintf(fmt, args);                                                                \
        va_end(args);                                                                      \
    }

#define MIK__BLE_NPL_LOG_LEVEL_DEBUG 0
#define MIK__BLE_NPL_LOG_LEVEL_INFO 1
#define MIK__BLE_NPL_LOG_LEVEL_WARN 2
#define MIK__BLE_NPL_LOG_LEVEL_ERROR 3
#define MIK__BLE_NPL_LOG_LEVEL_CRITICAL 4

#endif /* _NIMBLE_NPL_OS_LOG_H_ */
