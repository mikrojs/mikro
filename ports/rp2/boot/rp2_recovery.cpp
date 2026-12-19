/* Recovery window: the ESP32's mik_recovery.cpp over the USB CDC transport.
 * Opens at the start of every session, which on RP2 is every app restart as
 * well as every chip reset. */

#include "rp2_boot.h"

#include <cstddef>
#include <cstdint>

#include "FreeRTOS.h"
#include "pico/platform/sections.h"
#include "pico/time.h"
#include "rp2_cdc.h"
#include "task.h"

/* Magic word in RAM the runtime does not initialise: it survives a watchdog
 * or RUN-pin reset, while a cold boot will (almost certainly) see garbage. */
#define MIK_RECOVERY_MAGIC 0x4D494B53u /* 'M','I','K','S' */

static uint32_t __uninitialized_ram(s_mik_recovery_magic);

/* Sync sequence host tools send during the recovery window. */
static const char SYNC_BYTES[] = "MIKSAFE\n";

static int64_t now_us(void) {
    return static_cast<int64_t>(to_us_since_boot(get_absolute_time()));
}

/* Drain any bytes still sitting in the CDC buffer after a trigger, so the
 * tail of the host's "MIKSAFE\n" flood is not parsed as a TLV frame. Stops
 * once no bytes arrive for drain_idle_ms. */
static void drain_stdin(int drain_idle_ms) {
    int64_t idle_deadline_us = now_us() + static_cast<int64_t>(drain_idle_ms) * 1000;
    while (now_us() < idle_deadline_us) {
        uint8_t buf[64];
        if (mik__rp2_cdc_read(buf, sizeof(buf), nullptr) > 0) {
            idle_deadline_us = now_us() + static_cast<int64_t>(drain_idle_ms) * 1000;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

bool mik__rp2_check_recovery(int timeout_ms) {
    /* Double-reset path: the previous boot set the magic and was reset
     * before it could clear it. Clear it now so the next boot is normal. */
    if (s_mik_recovery_magic == MIK_RECOVERY_MAGIC) {
        s_mik_recovery_magic = 0;
        drain_stdin(200);
        return true;
    }

    /* Set for the duration of the window: a reset while we are here means
     * safe mode on the next boot. */
    s_mik_recovery_magic = MIK_RECOVERY_MAGIC;

    const size_t sync_len = sizeof(SYNC_BYTES) - 1;
    size_t matched = 0;

    int64_t deadline_us = now_us() + static_cast<int64_t>(timeout_ms) * 1000;
    while (now_us() < deadline_us) {
        uint8_t buf[16];
        int n = mik__rp2_cdc_read(buf, sizeof(buf), nullptr);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                if (buf[i] == SYNC_BYTES[matched]) {
                    matched++;
                    if (matched == sync_len) {
                        s_mik_recovery_magic = 0;
                        drain_stdin(200);
                        return true;
                    }
                } else {
                    matched = (buf[i] == SYNC_BYTES[0]) ? 1 : 0;
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    /* Window expired with no trigger; clear the magic. */
    s_mik_recovery_magic = 0;
    return false;
}
