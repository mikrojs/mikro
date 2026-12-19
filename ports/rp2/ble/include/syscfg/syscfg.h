/* NimBLE's settings for the Pico 2 W, over the defaults in NimBLE's
 * porting/nimble/include/syscfg/syscfg.h. Every file that includes a NimBLE
 * header reaches this one first, so they all agree on the struct layouts. */
#pragma once

/* The host runs here; the controller is the CYW43439, over its HCI
 * (ble_transport_cyw43.c). */
#define MYNEWT_VAL_BLE_TRANSPORT_LL__socket (0)
#define MYNEWT_VAL_BLE_TRANSPORT_LL__custom (1)

/* native:mikro/ble is a peripheral and broadcaster only, without pairing. */
#define MYNEWT_VAL_BLE_ROLE_CENTRAL (0)
#define MYNEWT_VAL_BLE_ROLE_OBSERVER (0)
#define MYNEWT_VAL_BLE_SM_LEGACY (0)
#define MYNEWT_VAL_BLE_SM_SC (0)

/* MIK_BLE_MAX_CONNECTIONS in mik_ble.cpp. */
#define MYNEWT_VAL_BLE_MAX_CONNECTIONS (4)

/* Buffers are static, so every app pays for them: fewer than the defaults,
 * with no scanning to fill the discardable event pool. */
#define MYNEWT_VAL_BLE_TRANSPORT_EVT_DISCARDABLE_COUNT (2)
#define MYNEWT_VAL_BLE_TRANSPORT_ACL_FROM_LL_COUNT (6)
/* No isochronous channels (LE Audio). */
#define MYNEWT_VAL_BLE_TRANSPORT_ISO_FROM_LL_COUNT (0)

#include_next <syscfg/syscfg.h>
