#include "rp2_cdc.h"

#include <cerrno>

#include "pico.h"
#include "task.h"
#include "tusb.h"

/* Zero-progress bound for a write, as mik__console_write has on ESP32. */
static constexpr uint32_t kWriteTimeoutMs = 10000;

static StackType_t s_usb_stack[MIK_RP2_USB_TASK_STACK_WORDS];
static StaticTask_t s_usb_tcb;

/* Set when a write timed out on a full TX FIFO: nobody is reading. Later
 * writes drop at once until the host drains the FIFO. */
static bool s_tx_stalled = false;

static void mik__rp2_usb_task(void* arg) {
    (void)arg;
    /* Init with the scheduler running: the USB IRQ posts to a FreeRTOS queue. */
    const tusb_rhport_init_t init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_AUTO};
    if (!tusb_init(0, &init)) {
        panic("tusb_init failed");
    }
    while (true) {
        tud_task();
    }
}

void mik__rp2_usb_start(void) {
    xTaskCreateStatic(mik__rp2_usb_task, "usb", MIK_RP2_USB_TASK_STACK_WORDS, nullptr,
                      MIK_RP2_USB_TASK_PRIORITY, s_usb_stack, &s_usb_tcb);
}

void mik__rp2_usb_detach(void) {
    tud_disconnect();
}

void mik__rp2_usb_attach(void) {
    tud_connect();
}

int mik__rp2_cdc_read(uint8_t* buf, size_t size, void* ctx) {
    (void)ctx;
    uint32_t n = tud_cdc_read(buf, size);
    if (n == 0) {
        /* The protocol treats 0 as end of stream. */
        errno = EAGAIN;
        return -1;
    }
    return static_cast<int>(n);
}

void mik__rp2_cdc_write(const void* buf, size_t len, void* ctx) {
    (void)ctx;
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    TickType_t last_progress = xTaskGetTickCount();
    while (len > 0) {
        /* Not configured, or the bus is suspended: no host to deliver to. */
        if (!tud_ready()) {
            return;
        }
        /* DTR is not required: a configured host with the port open polls the
         * IN endpoint, so the FIFO drains. One that never drains has no reader. */
        uint32_t room = tud_cdc_write_available();
        if (room == 0) {
            if (s_tx_stalled ||
                xTaskGetTickCount() - last_progress > pdMS_TO_TICKS(kWriteTimeoutMs)) {
                s_tx_stalled = true;
                return;
            }
            vTaskDelay(1);
            continue;
        }
        s_tx_stalled = false;
        /* Never more than fits: without DTR TinyUSB's TX FIFO overwrites old data. */
        uint32_t n = tud_cdc_write(p, len < room ? len : room);
        tud_cdc_write_flush();
        p += n;
        len -= n;
        last_progress = xTaskGetTickCount();
    }
}
