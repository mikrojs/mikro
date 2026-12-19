/* MIKPlatform for the Pico SDK (bare metal, newlib). */

#include "boot/rp2_boot.h"
#include "mikrojs/platform.h"
#include "mikrojs/udp.h"
#include "rp2_fs.h"
#include "rp2_identity.h"
#include "rp2_sleep.h"

#include <malloc.h>

#include <cstdarg>
#include <cstdio>

#include "FreeRTOS.h"
#include "hardware/watchdog.h"
#include "pico/rand.h"
#include "pico/stdio.h"
#include "pico/time.h"
#include "task.h"
#include "timers.h"

extern "C" char __end__;
extern "C" char __HeapLimit;

static size_t pico_min_free = SIZE_MAX;

static int64_t pico_get_boot_us(void) {
    return static_cast<int64_t>(to_us_since_boot(get_absolute_time()));
}

static uint32_t pico_random(void) {
    return get_rand_32();
}

static void pico_restart(void) {
    watchdog_reboot(0, 0, 0);
    while (true) {
        tight_loop_contents();
    }
}

/* ── Watchdog ─────────────────────────────────────────────────────
 * The ESP32's task watchdog resets the chip when the JS task goes 60 s without
 * a feed. The RP2350 hardware watchdog tops out at about 16 s, so a FreeRTOS
 * timer reloads it every second for as long as the JS task has fed within the
 * timeout. The timer task has the highest priority, and a flash erase keeps
 * interrupts off for at most about 400 ms, well inside the hardware timeout.
 * A hang with interrupts off (a fault handler) stops the timer too. */
static constexpr uint32_t kHwWatchdogMs = 5000;
static volatile TickType_t s_wdt_fed_at;

static void pico_feed_watchdog(void) {
    s_wdt_fed_at = xTaskGetTickCount();
}

static void watchdog_tick(TimerHandle_t timer) {
    (void)timer;
    /* A reboot request (restart(), picotool's reset to BOOTSEL) reprograms the
     * watchdog with a delay of at most 100 ms; reloading it would stall the
     * reboot. Fed every second, our own countdown never gets this low. */
    if (watchdog_get_time_remaining_ms() < 1000) return;
    if (xTaskGetTickCount() - s_wdt_fed_at < pdMS_TO_TICKS(MIK_RP2_WATCHDOG_TIMEOUT_S * 1000)) {
        watchdog_update();
    }
}

void mik__rp2_watchdog_start(void) {
    static StaticTimer_t timer_buf;
    static TimerHandle_t timer = nullptr;
    if (timer) return;
    /* watchdog_enable() marks scratch[4], which the reset reason reads, so
     * latch this boot's reason first. */
    mik__rp2_get_reset_reason();
    pico_feed_watchdog();
    watchdog_enable(kHwWatchdogMs, true);
    timer = xTimerCreateStatic("wdt", pdMS_TO_TICKS(1000), pdTRUE, nullptr, watchdog_tick,
                               &timer_buf);
    xTimerStart(timer, 0);
}

/* Every cooperative yield feeds the watchdog, as on ESP32: between jobs, in
 * the serve loop's wait, and while the app is paused. */
static void pico_yield(void) {
    pico_feed_watchdog();
    vTaskDelay(1);
}

static size_t pico_get_total_system_mem(void) {
    return static_cast<size_t>(&__HeapLimit - &__end__);
}

/* fordblks only covers memory already taken with sbrk, so count from the
 * heap region instead. */
static size_t pico_get_free_system_mem(void) {
    size_t free_bytes = pico_get_total_system_mem() - mallinfo().uordblks;
    if (free_bytes < pico_min_free) {
        pico_min_free = free_bytes;
    }
    return free_bytes;
}

static size_t pico_get_min_free_system_mem(void) {
    pico_get_free_system_mem();
    return pico_min_free;
}

static const char* pico_get_chip_name(void) {
#if PICO_RP2350
    return "rp2350";
#else
    return "rp2040";
#endif
}

static void pico_get_chip_info(MIKChipInfo* info) {
    info->cores = NUM_CORES;
#if PICO_RP2350
    info->revision = rp2350_chip_version();
#else
    info->revision = rp2040_chip_version();
#endif
    info->flash = PICO_FLASH_SIZE_BYTES;
}

static bool pico_get_fs_info(const char* label, size_t* total, size_t* used) {
    (void)label;
    return mik__rp2_fs_info(total, used);
}

static int s_log_level = MIK_LOG_WARN;
/* Frame writes take no lock, so only one task may send them. */
static TaskHandle_t s_log_task = nullptr;

void mik__rp2_set_log_level(int level) {
    s_log_level = level;
}

void mik__rp2_bind_log_task(void) {
    s_log_task = xTaskGetCurrentTaskHandle();
}

static void pico_log(int level, const char* tag, const char* fmt, ...) {
    if (level < MIK_LOG_ERROR || level > s_log_level) return;
    /* 512: a full OTA line (MIKOtaClient::Log) plus the level and tag. */
    char buf[512];
    int n = snprintf(buf, sizeof(buf), "[%s] %s: ", mik_log_level_name(level), tag);
    if (n < 0) return;
    if (static_cast<size_t>(n) >= sizeof(buf)) n = static_cast<int>(sizeof(buf)) - 1;
    va_list args;
    va_start(args, fmt);
    int m = vsnprintf(buf + n, sizeof(buf) - n, fmt, args);
    va_end(args);
    size_t total = static_cast<size_t>(n) + static_cast<size_t>(m < 0 ? 0 : m);
    if (total >= sizeof(buf)) total = sizeof(buf) - 1;
    printf("%.*s\n", static_cast<int>(total), buf);
    if (mik__repl_is_protocol_mode() && xTaskGetCurrentTaskHandle() == s_log_task) {
        uint8_t type = level == MIK_LOG_ERROR ? MIK_MSG_ERROR : MIK_MSG_WARN;
        if (level > MIK_LOG_WARN) type = MIK_MSG_LOG;
        /* The frame's tap writes the file log too. */
        mik__repl_proto_send_output(type, buf, total);
    } else {
        mik_logfile_log(buf, total);
    }
}

static int pico_stdout_write(const void* buf, size_t len) {
    return stdio_put_string(static_cast<const char*>(buf), static_cast<int>(len), false, true);
}

/* Non-blocking: the loop polls this every pass. */
static int pico_stdin_read(void* buf, size_t len) {
    int n = stdio_get_until(static_cast<char*>(buf), static_cast<int>(len), get_absolute_time());
    return n < 0 ? 0 : n;
}

static const MIKPlatform pico_platform = {
    .get_boot_us = pico_get_boot_us,
    .get_rtc_us = mik__rp2_rtc_us,
    .random = pico_random,
    .restart = pico_restart,
    .deep_sleep_us = mik__rp2_deep_sleep_us,
    .yield = pico_yield,
    .feed_watchdog = pico_feed_watchdog,
    .get_free_system_mem = pico_get_free_system_mem,
    .get_min_free_system_mem = pico_get_min_free_system_mem,
    .get_total_system_mem = pico_get_total_system_mem,
    .get_largest_free_system_mem = pico_get_free_system_mem,
    .get_free_internal_mem = pico_get_free_system_mem,
    .get_largest_free_internal_mem = pico_get_free_system_mem,
    .get_fs_info = pico_get_fs_info,
    .log = pico_log,
    .stdout_write = pico_stdout_write,
    .stderr_write = pico_stdout_write,
    .stdin_read = pico_stdin_read,
    .get_device_id = mik__rp2_get_device_id,
    .get_device_name = mik__rp2_get_device_name,
    .set_device_name = mik__rp2_set_device_name,
    .get_reset_reason = mik__rp2_get_reset_reason,
    .get_wakeup_cause = mik__rp2_get_wakeup_cause,
    .get_chip_name = pico_get_chip_name,
    .get_chip_info = pico_get_chip_info,
};

static const MIKPlatform* current_platform = &pico_platform;

void MIK_SetPlatform(const MIKPlatform* platform) {
    current_platform = platform;
}

const MIKPlatform* MIK_GetPlatform(void) {
    return current_platform;
}

const MIKPlatform* MIK_DefaultPOSIXPlatform(void) {
    return &pico_platform;
}

#if !CYW43_LWIP
/* mik_udp.cpp needs BSD sockets, which come with lwIP on boards with WiFi. */
JSModuleDef* mik__udp_init(JSContext* ctx) {
    (void)ctx;
    return nullptr;
}

bool mik__udp_has_open_sockets(JSContext* ctx) {
    (void)ctx;
    return false;
}
#endif
