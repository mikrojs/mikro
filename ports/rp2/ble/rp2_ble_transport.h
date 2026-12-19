/* NimBLE's HCI transport to the CYW43439 (ble_transport_cyw43.c). */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Carries HCI packets while true. While false, sends fail and packets from
 * the controller are read and dropped. */
void mik__rp2_ble_transport_ready(bool ready);

#ifdef __cplusplus
}
#endif
