/* TinyUSB configuration: one CDC port for the Mikro.js protocol, plus the
 * SDK's picotool reset interface. */

#ifndef MIK_RP2_TUSB_CONFIG_H
#define MIK_RP2_TUSB_CONFIG_H

/* The SDK's reset_interface.c gets its PICO_STDIO_USB_* switches through
 * tusb.h. CMake sets the ones that default to off with tinyusb_device linked. */
#include "pico/stdio_usb.h"

/* CFG_TUSB_MCU, CFG_TUSB_OS and CFG_TUSB_DEBUG come from the SDK's TinyUSB
 * CMake. It picks OPT_OS_PICO unless TINYUSB_OPT_OS is set before pico_sdk_init(). */
#if CFG_TUSB_OS != OPT_OS_FREERTOS
#error "set(TINYUSB_OPT_OS OPT_OS_FREERTOS) before pico_sdk_init()"
#endif

#define CFG_TUD_ENABLED 1
#define CFG_TUD_CDC 1
#define CFG_TUD_VENDOR 0

/* RX holds one deploy chunk frame (2048 + 5 byte header) with room to spare,
 * as the ESP32 console does. EP buffers are one full-speed bulk packet. */
#define CFG_TUD_CDC_RX_BUFSIZE 4096
#define CFG_TUD_CDC_TX_BUFSIZE 2048
#define CFG_TUD_CDC_EP_BUFSIZE 64

#endif
