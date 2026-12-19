/* USB CDC transport for the Mikro.js protocol (MIKReplTransport read/write). */

#pragma once

#include <cstddef>
#include <cstdint>

#include "FreeRTOS.h"

/* Above the JS task (tskIDLE_PRIORITY + 1), so enumeration and control
 * transfers are served while JS is busy. */
#define MIK_RP2_USB_TASK_PRIORITY (tskIDLE_PRIORITY + 2)

/* In words. TinyUSB's FreeRTOS example runs CDC + MSC in 192; the rest covers
 * the M33 FPU context frame and the reset interface's ROM calls. */
#define MIK_RP2_USB_TASK_STACK_WORDS 512

/* Creates the USB task, which brings up TinyUSB and then serves it. Callable
 * before or after the scheduler starts. */
void mik__rp2_usb_start(void);

/* Drop off the bus and come back, so the host sees an unplug around a sleep. */
void mik__rp2_usb_detach(void);
void mik__rp2_usb_attach(void);

/* Non-blocking: bytes read, or -1 with errno = EAGAIN. Never 0. */
int mik__rp2_cdc_read(uint8_t* buf, size_t size, void* ctx);

/* Delivers all of buf, blocking the calling task while the host drains. Drops
 * when no host is configured or the host has stopped reading. */
void mik__rp2_cdc_write(const void* buf, size_t len, void* ctx);
