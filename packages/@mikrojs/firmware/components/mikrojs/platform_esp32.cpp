#include "mikrojs/platform.h"
#include "mikrojs_esp32.h"

#include <esp_attr.h>
#include <esp_chip_info.h>
#include <esp_flash.h>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_netif.h>
#ifdef CONFIG_SPIRAM
#include <esp_psram.h>
#endif
#include <nanocbor/nanocbor.h>
#include <nvs.h>
#include <esp_random.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_rtc_time.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <soc/soc_caps.h>
#if CONFIG_ESP_TASK_WDT_EN
#include <esp_task_wdt.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

/* Check for LittleFS availability (optional — only used for .df directive) */
#ifdef CONFIG_LITTLEFS_MAX_PARTITIONS
#include <esp_littlefs.h>
#define HAS_LITTLEFS 1
#else
#define HAS_LITTLEFS 0
#endif

static int64_t esp32_get_boot_us(void) {
    return esp_timer_get_time();
}

static int64_t esp32_get_rtc_us(void) {
    return (int64_t)esp_rtc_get_time_us();
}

static uint32_t esp32_random(void) {
    return esp_random();
}

static void esp32_restart(void) {
    esp_restart();
}

static void esp32_deep_sleep_us(uint64_t us) {
    /* Flush + close the file log so buffered lines reach flash; deep sleep
     * reboots the chip on wake, same as mik__sleep_deep does for the JS API. */
    mik_logfile_close();
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_timer_wakeup(us);
    esp_deep_sleep_start();
    /* Never reached */
}

/* task_wdt.c is only compiled under CONFIG_ESP_TASK_WDT_EN (the header has no
 * guard), so every TWDT call is wrapped; the test firmware turns it off. */
#if CONFIG_ESP_TASK_WDT_EN
static void esp32_feed_watchdog(void) {
    esp_task_wdt_reset();
}
#endif

/* When the loop task last blocked. A wake already pending ends a wait at once,
 * so a producer that wakes faster than a pass (a fast GPIO signal) could keep
 * the task from blocking, and IDLE, which the task watchdog checks, would
 * starve. Like mik__maybe_yield, sleep one tick per second of that. */
static int64_t s_last_block_us = 0;

/* A sleep lasts until the next tick: one per pass caps a busy loop at one pass per
 * tick. Short, because IDLE frees exited tasks' stacks only while the task sleeps. */
#define MIK__YIELD_SLEEP_INTERVAL_US (100 * 1000)

static void esp32_yield(void) {
    /* Every cooperative yield feeds the TWDT: between jobs and when the
     * serve loop has work due now. */
#if CONFIG_ESP_TASK_WDT_EN
    esp_task_wdt_reset();
#endif
    if (esp_timer_get_time() - s_last_block_us >= MIK__YIELD_SLEEP_INTERVAL_US) {
        vTaskDelay(1);
        s_last_block_us = esp_timer_get_time();
    } else {
        taskYIELD();
    }
}

/* The task that blocks in esp32_wait (the main task), bound on its first
 * wait. Producers on other tasks and in ISRs notify it. */
static TaskHandle_t s_loop_task = nullptr;

/* Wakes use notification index 1. Index 0 is the one ulTaskNotifyTake, driver
 * code and pthread_join use, and native code on the JS task may block on it. */
#define MIK__WAKE_INDEX 1
static_assert(configTASK_NOTIFICATION_ARRAY_ENTRIES > MIK__WAKE_INDEX,
              "the loop's wake needs a second task notification: set "
              "CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=2 in sdkconfig, or delete sdkconfig "
              "and re-run `mikro idf set-target` so sdkconfig.defaults applies");

/* A wait shorter than this ends at its deadline, on s_wait_timer. A tick timeout
 * ends on a tick, which is up to 10 ms late at the default 100 Hz. */
#define MIK__WAIT_TIMER_BELOW_US (100 * 1000)

/* One-shot, running only while the task blocks in a short wait. */
static esp_timer_handle_t s_wait_timer = nullptr;

/* Runs on the esp_timer task (ESP_TIMER_TASK dispatch), not in an ISR. */
static void esp32_wait_timer_cb(void*) {
    xTaskNotifyGiveIndexed(s_loop_task, MIK__WAKE_INDEX);
}

static void esp32_wait(int64_t timeout_us) {
    if (!s_loop_task) {
        /* Bind and return: a wake that raced this first call is not lost. */
        s_loop_task = xTaskGetCurrentTaskHandle();
        esp_timer_create_args_t args = {};
        args.callback = esp32_wait_timer_cb;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "mik_wait";
        esp_timer_create(&args, &s_wait_timer);
        return;
    }
#if CONFIG_ESP_TASK_WDT_EN
    esp_task_wdt_reset();
#endif
    if (ulTaskNotifyTakeIndexed(MIK__WAKE_INDEX, pdTRUE, 0) == 0) {
        /* Whole ticks, rounded down. FreeRTOS counts from the current partial
         * tick, so a block of n ticks lasts between n - 1 and n ticks. */
        TickType_t ticks = (TickType_t)(timeout_us * configTICK_RATE_HZ / 1000000);
        if (timeout_us < MIK__WAIT_TIMER_BELOW_US &&
            esp_timer_start_once(s_wait_timer, timeout_us) == ESP_OK) {
            /* Two ticks more, so the tick timeout ends after the timer. A callback
             * on its way when the timer stops leaves a wake for the next wait. */
            ulTaskNotifyTakeIndexed(MIK__WAKE_INDEX, pdTRUE, ticks + 2);
            esp_timer_stop(s_wait_timer);
        } else {
            /* Ends early or on time, and the next pass waits the rest. Only a
             * wait under one tick, when the timer did not start, ends late. */
            ulTaskNotifyTakeIndexed(MIK__WAKE_INDEX, pdTRUE, ticks ? ticks : 1);
        }
        s_last_block_us = esp_timer_get_time();
    } else if (esp_timer_get_time() - s_last_block_us >= 1000 * 1000) {
        vTaskDelay(1);
        s_last_block_us = esp_timer_get_time();
    }
#if CONFIG_ESP_TASK_WDT_EN
    esp_task_wdt_reset();
#endif
}

static void esp32_wake(void) {
    if (s_loop_task) xTaskNotifyGiveIndexed(s_loop_task, MIK__WAKE_INDEX);
}

/* IRAM: called from handlers that run while the flash cache is off (the
 * GPIO and UART ISRs are installed with ESP_INTR_FLAG_IRAM). */
void IRAM_ATTR MIK_WakeFromISR(void) {
    if (!s_loop_task) return;
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveIndexedFromISR(s_loop_task, MIK__WAKE_INDEX, &woken);
    portYIELD_FROM_ISR(woken);
}

static size_t esp32_get_free_system_mem(void) {
    return esp_get_free_heap_size();
}

static size_t esp32_get_min_free_system_mem(void) {
    return esp_get_minimum_free_heap_size();
}

static size_t esp32_get_total_system_mem(void) {
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_8BIT);
    return info.total_free_bytes + info.total_allocated_bytes;
}

static size_t esp32_get_largest_free_system_mem(void) {
    return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
}

static size_t esp32_get_free_internal_mem(void) {
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
}

static size_t esp32_get_largest_free_internal_mem(void) {
    return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
}

static void* esp32_malloc_psram(size_t size) {
#ifdef CONFIG_SPIRAM
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    (void)size;
    return NULL;
#endif
}

static void* esp32_calloc_psram(size_t count, size_t size) {
#ifdef CONFIG_SPIRAM
    return heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    (void)count;
    (void)size;
    return NULL;
#endif
}

static void* esp32_realloc_psram(void* ptr, size_t size) {
#ifdef CONFIG_SPIRAM
    return heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    (void)ptr;
    (void)size;
    return NULL;
#endif
}

static size_t esp32_malloc_usable_size(const void* ptr) {
    return heap_caps_get_allocated_size(const_cast<void*>(ptr));
}

static bool esp32_get_fs_info(const char* label, size_t* total, size_t* used) {
#if HAS_LITTLEFS
    return esp_littlefs_info(label, total, used) == ESP_OK;
#else
    (void)label;
    (void)total;
    (void)used;
    return false;
#endif
}

/* JS stdio (console.log / console.error / REPL input) goes through
 * the same auto-detecting USB-Serial/JTAG + UART0 console that
 * mik_serial_io.cpp manages. Bypasses newlib stdio / VFS so early
 * boot doesn't pull in the USB-JTAG VFS on battery-boot-fragile
 * boards. mik__console_write already handles the "no host attached"
 * case for USB-JTAG by dropping the payload silently. */

static int esp32_stdout_write(const void* buf, size_t len) {
    return mik__console_write(buf, len);
}

static int esp32_stderr_write(const void* buf, size_t len) {
    return mik__console_write(buf, len);
}

static int esp32_stdin_read(void* buf, size_t len) {
    return mik__console_read(buf, len);
}

/* Base MAC (6 bytes) encoded as Crockford's Base32 (10 lowercase chars).
 * Lossless: decode the 10 chars to recover the original 6 MAC bytes.
 * Crockford's Base32 excludes I, L, O, U to avoid visual ambiguity. */
/* The name pair lives in mik.sys under `name`, stored the way every other
 * mik.sys value is: a CBOR text-string blob, so `mikro/kv/nvs` and CMD_KV_SET
 * both read and write it unchanged. */
static char esp32_device_name[128] = {0};

static const char* esp32_get_device_name(void) {
    nvs_handle_t handle;
    if (nvs_open("mik.sys", NVS_READONLY, &handle) != ESP_OK) return NULL;

    size_t len = 0;
    if (nvs_get_blob(handle, "name", NULL, &len) != ESP_OK || len == 0 || len > 256) {
        nvs_close(handle);
        return NULL;
    }
    uint8_t buf[256];
    esp_err_t err = nvs_get_blob(handle, "name", buf, &len);
    nvs_close(handle);
    if (err != ESP_OK) return NULL;

    nanocbor_value_t decoder;
    nanocbor_decoder_init(&decoder, buf, len);
    const uint8_t* str = NULL;
    size_t str_len = 0;
    if (nanocbor_get_tstr(&decoder, &str, &str_len) < 0) return NULL;
    if (str_len == 0 || str_len >= sizeof(esp32_device_name)) return NULL;

    memcpy(esp32_device_name, str, str_len);
    esp32_device_name[str_len] = '\0';
    return esp32_device_name;
}

static void esp32_set_device_name(const char* value) {
    nvs_handle_t handle;
    if (nvs_open("mik.sys", NVS_READWRITE, &handle) != ESP_OK) return;

    if (!value || value[0] == '\0') {
        nvs_erase_key(handle, "name");
        nvs_commit(handle);
        nvs_close(handle);
        return;
    }

    size_t value_len = strlen(value);
    uint8_t buf[256];
    nanocbor_encoder_t enc;
    nanocbor_encoder_init(&enc, buf, sizeof(buf));
    if (nanocbor_put_tstrn(&enc, value, value_len) < 0) {
        nvs_close(handle);
        return;
    }
    nvs_set_blob(handle, "name", buf, nanocbor_encoded_len(&enc));
    nvs_commit(handle);
    nvs_close(handle);
}

static const char* esp32_get_device_id(void) {
    static const char cb32[] = "0123456789abcdefghjkmnpqrstvwxyz";
    static char id[11] = {0};  /* 6 bytes (48 bits) -> 10 x 5-bit chars + NUL */
    if (id[0] == '\0') {
        uint8_t m[6];
        /* Use the 48-bit base MAC, NOT esp_efuse_mac_get_default(): on 802.15.4
         * chips (C6/H2) the factory MAC is an 8-byte EUI-64, so that call writes
         * 8 bytes (overflowing this 6-byte buffer) and a 6-byte read yields the
         * OUI+FF:FE prefix rather than a unique chip id. esp_read_mac(ESP_MAC_BASE)
         * returns the proper 48-bit base MAC on every target. */
        esp_read_mac(m, ESP_MAC_BASE);
        /* Pack 6 bytes into a 48-bit value, then extract 5 bits at a time
         * from the most significant end. */
        uint64_t v = ((uint64_t)m[0] << 40) | ((uint64_t)m[1] << 32) |
                     ((uint64_t)m[2] << 24) | ((uint64_t)m[3] << 16) |
                     ((uint64_t)m[4] << 8) | (uint64_t)m[5];
        for (int i = 9; i >= 0; i--) {
            id[i] = cb32[v & 0x1f];
            v >>= 5;
        }
    }
    return id;
}

static const char* esp32_get_reset_reason(void) {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:
            return "power-on";
        case ESP_RST_EXT:
            return "external";
        case ESP_RST_SW:
            return "software";
        case ESP_RST_PANIC:
            return MIK_RESET_PANIC;
        case ESP_RST_INT_WDT:
            return MIK_RESET_INT_WATCHDOG;
        case ESP_RST_TASK_WDT:
            return MIK_RESET_TASK_WATCHDOG;
        case ESP_RST_WDT:
            return MIK_RESET_WATCHDOG;
        case ESP_RST_DEEPSLEEP:
            return "deep-sleep";
        case ESP_RST_BROWNOUT:
            return MIK_RESET_BROWNOUT;
        case ESP_RST_SDIO:
            return "sdio";
        case ESP_RST_USB:
            return "usb";
        case ESP_RST_JTAG:
            return "jtag";
        case ESP_RST_EFUSE:
            return "efuse";
        case ESP_RST_PWR_GLITCH:
            return "power-glitch";
        case ESP_RST_CPU_LOCKUP:
            return "cpu-lockup";
        default:
            return "unknown";
    }
}

static const char* esp32_get_wakeup_cause(void) {
    uint32_t causes = esp_sleep_get_wakeup_causes();
    if (causes & BIT(ESP_SLEEP_WAKEUP_TIMER)) return "timer";
    if (causes & BIT(ESP_SLEEP_WAKEUP_EXT0)) return "ext0";
    if (causes & BIT(ESP_SLEEP_WAKEUP_EXT1)) return "ext1";
    if (causes & BIT(ESP_SLEEP_WAKEUP_GPIO)) return "gpio";
    if (causes & BIT(ESP_SLEEP_WAKEUP_TOUCHPAD)) return "touchpad";
    if (causes & BIT(ESP_SLEEP_WAKEUP_ULP)) return "ulp";
    return "undefined";
}

static void esp32_log(int level, const char* tag, const char* fmt, ...) {
    /* Map MIK_LOG_xxx to ESP_LOG_xxx for the runtime filter check. */
    esp_log_level_t esp_level;
    switch (level) {
        case MIK_LOG_ERROR:
            esp_level = ESP_LOG_ERROR;
            break;
        case MIK_LOG_WARN:
            esp_level = ESP_LOG_WARN;
            break;
        case MIK_LOG_INFO:
            esp_level = ESP_LOG_INFO;
            break;
        case MIK_LOG_DEBUG:
            esp_level = ESP_LOG_DEBUG;
            break;
        case MIK_LOG_VERBOSE:
            esp_level = ESP_LOG_VERBOSE;
            break;
        default:
            return;
    }

    /* Apply the same runtime tag filter esp_log_writev would. We can't
     * delegate to esp_log_writev directly because it passes fmt straight
     * to vprintf without a prefix or newline, and we want a cross-platform
     * `[LEVEL] tag: ...` shape that's visually distinct from ESP-IDF's
     * own `D (12345) tag: ...` subsystem logs. */
    esp_log_level_t tag_level = esp_log_level_get(tag);
    if (tag_level == ESP_LOG_NONE || esp_level > tag_level) return;

    /* Route through mik__console_write rather than printf so the file-log
     * tap captures these lines along with JS console output. */
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[%s] %s: ", mik_log_level_name(level), tag);
    if (n < 0) return;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    va_list args;
    va_start(args, fmt);
    int m = vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, args);
    va_end(args);
    if (m < 0) m = 0;
    size_t total = (size_t)n + (size_t)m;
    if (total >= sizeof(buf)) total = sizeof(buf) - 1;
    /* Replace trailing NUL with newline; if exactly full, overwrite last byte. */
    buf[total] = '\n';
    mik__console_write(buf, total + 1);
}

/* Start lwip's tcpip thread. esp_netif_init is idempotent (INVALID_STATE
 * on a second call); the wifi and http modules run it too and share the
 * result. */
static void esp32_net_init(void) {
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE("mikrojs", "esp_netif_init failed: %s", esp_err_to_name(err));
    }
}

static const char* esp32_get_chip_name(void) {
    return CONFIG_IDF_TARGET;
}

static void esp32_get_chip_info(MIKChipInfo* info) {
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    info->cores = chip_info.cores;
    info->revision = chip_info.revision;

    /* Callers use the features to decide whether an optional module will
     * work, so a radio only counts when the silicon has it AND the stack
     * behind it was compiled in. */
    static const char* features[6]; /* the five names below + NULL */
    size_t n = 0;
#ifdef CONFIG_MIKROJS_WIFI
    if (chip_info.features & CHIP_FEATURE_WIFI_BGN) features[n++] = "wifi";
#endif
#ifdef MIK__BLE_MODULE
    if (chip_info.features & CHIP_FEATURE_BLE) features[n++] = "ble";
#endif
#ifdef CONFIG_BT_ENABLED
    if (chip_info.features & CHIP_FEATURE_BT) features[n++] = "bt";
#endif
    /* No stack to gate on: mikrojs has no 802.15.4 API, so this stays a
     * plain silicon report. */
    if (chip_info.features & CHIP_FEATURE_IEEE802154) features[n++] = "ieee802154";
    /* mikro/matter is opt-in firmware: without the stack the module isn't built. */
#ifdef CONFIG_MIKROJS_MATTER
    features[n++] = "matter";
#endif
    features[n] = nullptr;
    info->features = features;

    uint32_t flash_size;
    info->flash = esp_flash_get_size(NULL, &flash_size) == ESP_OK ? flash_size : 0;
#ifdef CONFIG_SPIRAM
    info->psram = esp_psram_get_size();
#else
    info->psram = 0;
#endif
}

static const MIKPlatform esp32_platform = {
    .get_boot_us = esp32_get_boot_us,
    .get_rtc_us = esp32_get_rtc_us,
    .random = esp32_random,
    .restart = esp32_restart,
    .deep_sleep_us = esp32_deep_sleep_us,
    .yield = esp32_yield,
    .wait = esp32_wait,
    .wake = esp32_wake,
#if CONFIG_ESP_TASK_WDT_EN
    .feed_watchdog = esp32_feed_watchdog,
#else
    .feed_watchdog = nullptr,
#endif
    .get_free_system_mem = esp32_get_free_system_mem,
    .get_min_free_system_mem = esp32_get_min_free_system_mem,
    .get_total_system_mem = esp32_get_total_system_mem,
    .get_largest_free_system_mem = esp32_get_largest_free_system_mem,
    .get_free_internal_mem = esp32_get_free_internal_mem,
    .get_largest_free_internal_mem = esp32_get_largest_free_internal_mem,
    .malloc_psram = esp32_malloc_psram,
    .calloc_psram = esp32_calloc_psram,
    .realloc_psram = esp32_realloc_psram,
    .malloc_usable_size = esp32_malloc_usable_size,
    .get_fs_info = esp32_get_fs_info,
    .log = esp32_log,
    .stdout_write = esp32_stdout_write,
    .stderr_write = esp32_stderr_write,
    .stdin_read = esp32_stdin_read,
    .get_device_id = esp32_get_device_id,
    .get_device_name = esp32_get_device_name,
    .set_device_name = esp32_set_device_name,
    .get_reset_reason = esp32_get_reset_reason,
    .net_init = esp32_net_init,
    .get_wakeup_cause = esp32_get_wakeup_cause,
    .get_chip_name = esp32_get_chip_name,
    .get_chip_info = esp32_get_chip_info,
};

/*
 * Global platform pointer + API (replaces platform_posix.cpp for ESP32 builds).
 * The ESP32 platform is the default, so MIK_SetPlatform() doesn't need to be
 * called explicitly unless overriding.
 */
static const MIKPlatform* current_platform = &esp32_platform;

void MIK_SetPlatform(const MIKPlatform* platform) {
    current_platform = platform;
}

const MIKPlatform* MIK_GetPlatform(void) {
    return current_platform;
}

const MIKPlatform* MIK_DefaultPOSIXPlatform(void) {
    /* Not available on ESP32 — return the ESP32 platform instead */
    return &esp32_platform;
}
