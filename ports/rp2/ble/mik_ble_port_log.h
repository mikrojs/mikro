/* Logging for native:mikro/ble on the Pico 2 W (mikrojs/ble_port.h). Some call
 * sites run on the NimBLE host task, so this prints to UART0 like NimBLE's own
 * log and skips the platform log hook, which also writes the log file. */
#pragma once

#include <stdio.h>

#include "mikrojs/platform.h"

#define MIK_BLE_TAG "native:mikro/ble"
#define MIK_BLE_LOGW(fmt, ...) \
    printf("[%d] %s: " fmt "\n", MIK_LOG_WARN, MIK_BLE_TAG, ##__VA_ARGS__)
#define MIK_BLE_LOGE(fmt, ...) \
    printf("[%d] %s: " fmt "\n", MIK_LOG_ERROR, MIK_BLE_TAG, ##__VA_ARGS__)
