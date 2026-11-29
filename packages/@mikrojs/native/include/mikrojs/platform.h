#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* get_reset_reason() values the OTA trial verdict compares against: the
 * watchdog and panic resets count as a crash of the trial build, a brownout
 * as ambiguous. A platform reports these resets with these strings. */
#define MIK_RESET_PANIC "panic"
#define MIK_RESET_WATCHDOG "watchdog"
#define MIK_RESET_INT_WATCHDOG "interrupt-watchdog"
#define MIK_RESET_TASK_WATCHDOG "task-watchdog"
#define MIK_RESET_BROWNOUT "brownout"

/* What sys.board reports about the chip. `features` is NULL-terminated: "wifi",
 * "ble" and "bt" only with their stack compiled in, "ieee802154" on silicon alone. */
typedef struct MIKChipInfo {
    int cores;
    int revision;
    uint64_t flash;
    uint64_t psram;
    const char* const* features;
} MIKChipInfo;

typedef struct MIKPlatform {
    int64_t (*get_boot_us)(void);       /* High-res timer, resets on deep sleep */
    int64_t (*get_rtc_us)(void);        /* RTC timer, survives deep sleep */
    uint32_t (*random)(void);
    void (*restart)(void);
    /** Enter deep sleep for `us` microseconds; the timer wake reboots the
     *  chip, so this never returns on hardware. NULL on platforms without
     *  deep sleep (hosts), where callers fall back to restart(). */
    void (*deep_sleep_us)(uint64_t us);
    void (*yield)(void);
    /** Block the calling task until wake() is called or `timeout_us` elapses.
     *  A wake that arrives before the wait is kept: the next wait returns at
     *  once. The wait may end early, since the caller works out the timeout
     *  again; a wait that ends late delays the timer it was for. NULL where
     *  the platform has no blocking primitive; the serve loop then falls
     *  back to yield() between passes. */
    void (*wait)(int64_t timeout_us);
    /** End a wait in progress, from task context. NULL when wait is NULL. */
    void (*wake)(void);
    /** Feed the hardware task watchdog for the calling task. NULL where the
     *  platform has none (hosts) or the watchdog is compiled out. */
    void (*feed_watchdog)(void);
    size_t (*get_free_system_mem)(void);
    size_t (*get_min_free_system_mem)(void); /* All-time low watermark */
    size_t (*get_total_system_mem)(void);
    /** Largest contiguous free block (for diagnosing heap fragmentation:
     *  an allocation larger than this fails even if total free is bigger).
     *  On platforms without a native largest-block API, implementations
     *  may return the same value as get_free_system_mem. */
    size_t (*get_largest_free_system_mem)(void);
    /** Free internal-SRAM bytes. On chips with PSRAM this is the subset of
     *  free heap that lives in fast on-chip RAM, which is also what mbedTLS
     *  handshake buffers, WiFi/BLE drivers, and DMA-capable buffers compete
     *  for. Distinct from get_free_system_mem on PSRAM-equipped chips, where
     *  combined heap is dominated by PSRAM and hides internal-SRAM pressure.
     *  On hosts and chips without PSRAM, may return the same value as
     *  get_free_system_mem (or 0 if unavailable). */
    size_t (*get_free_internal_mem)(void);
    /** Largest contiguous free block in internal SRAM. Allocations that
     *  must land in internal RAM (such as mbedTLS record buffers) fail when
     *  this drops below their size, even when get_largest_free_system_mem
     *  reports plenty of contiguous PSRAM. Same fallback rules as
     *  get_free_internal_mem. */
    size_t (*get_largest_free_internal_mem)(void);
    /** Allocate `size` bytes from PSRAM/external RAM. Returns NULL if
     *  PSRAM is unavailable (host platforms, chips without PSRAM, or
     *  PSRAM exhaustion); the caller falls back to the regular allocator.
     *  On ESP32 with CONFIG_SPIRAM=y, implemented via heap_caps_malloc
     *  with MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT. The returned pointer is
     *  freed via standard free(). */
    void* (*malloc_psram)(size_t size);
    /** PSRAM-targeted calloc. Same fallback rules as malloc_psram. */
    void* (*calloc_psram)(size_t count, size_t size);
    /** PSRAM-targeted realloc. Grows or moves the allocation while keeping
     *  it in PSRAM. Same fallback rules as malloc_psram. */
    void* (*realloc_psram)(void* ptr, size_t size);
    /** Usable size of a live allocation made by this platform's allocators
     *  (malloc/calloc/realloc and the *_psram variants), as reported by
     *  libc malloc_usable_size / malloc_size or ESP-IDF's
     *  heap_caps_get_allocated_size. When provided, the runtime lets
     *  QuickJS account blocks by their real size instead of prepending a
     *  per-allocation size header (one word per live block). NULL keeps
     *  the header scheme. */
    size_t (*malloc_usable_size)(const void* ptr);
    bool (*get_fs_info)(const char* label, size_t* total, size_t* used);
    void (*log)(int level, const char* tag, const char* fmt, ...);
    int (*stdout_write)(const void* buf, size_t len);
    int (*stderr_write)(const void* buf, size_t len);
    int (*stdin_read)(void* buf, size_t len);
    /** Required. Return the device's unique identifier: a non-empty string,
     *  never NULL. On ESP32 this is the base MAC address encoded as Crockford's Base32
     *  (10 lowercase chars). The encoding is lossless: decoding yields the
     *  original 6 MAC bytes. The returned pointer must remain valid for the
     *  lifetime of the platform. */
    const char* (*get_device_id)(void);
    /** The device's stored name, or NULL when it has never been named. The
     *  value is opaque here: it is the `[rev, name]` pair the OTA check-in
     *  carries, kept as one string so the name and its revision can never be
     *  stored out of step. Backed by NVS on ESP32; host platforms keep it in
     *  memory for the process. The returned pointer must remain valid until
     *  the next set_device_name call. */
    const char* (*get_device_name)(void);
    /** Store the name pair, replacing any previous value. */
    void (*set_device_name)(const char* value);
    /** Reason the chip last reset, as a stable lowercase string. On ESP32
     *  this maps esp_reset_reason(): "power-on", "software", "panic",
     *  "watchdog", "interrupt-watchdog", "task-watchdog", "brownout",
     *  "deep-sleep", "external", "sdio", "usb", "jtag", "efuse",
     *  "power-glitch", "cpu-lockup", or "unknown". A clean restart()
     *  reports "software". Host platforms have no reset concept and return
     *  "unknown". The returned pointer must remain valid for the lifetime
     *  of the platform. */
    const char* (*get_reset_reason)(void);
    /** Bring up the TCP/IP stack if the platform has one that starts on
     *  demand. Called before a networking module creates its first socket;
     *  idempotent. NULL where sockets need no setup (hosts). On ESP32 the
     *  stack otherwise starts only as a side effect of the wifi or http
     *  module loading, and lwip aborts on a socket call before that. */
    void (*net_init)(void);
    /** What last woke the chip from sleep, as a stable lowercase string:
     *  "timer", "ext0", "ext1", "gpio", "touchpad", "ulp", or "undefined"
     *  when the boot was not a wake. NULL on platforms without deep sleep. */
    const char* (*get_wakeup_cause)(void);
    /** The chip the firmware runs on, as a stable lowercase id ("esp32c6",
     *  "rp2350"). NULL on hosts, where callers report "host". The returned
     *  pointer must remain valid for the lifetime of the platform. */
    const char* (*get_chip_name)(void);
    /** Facts for sys.board. NULL on hosts: 1 core, no flash, no features. */
    void (*get_chip_info)(MIKChipInfo* info);
} MIKPlatform;

/* Log levels (matching ESP-IDF ESP_LOG_xxx values) */
#define MIK_LOG_NONE 0
#define MIK_LOG_ERROR 1
#define MIK_LOG_WARN 2
#define MIK_LOG_INFO 3
#define MIK_LOG_DEBUG 4
#define MIK_LOG_VERBOSE 5

/* Return the canonical uppercase name for a log level ("ERROR", "WARN",
 * "INFO", "DEBUG", "VERBOSE", or "?" for unknown). Used by platform log
 * implementations to produce a consistent `[LEVEL] tag: message` prefix
 * across every target. Keeping this in libmikrojs (rather than letting
 * each platform roll its own) is what makes the format cross-platform:
 * add a new platform port and it inherits the format for free. */
static inline const char* mik_log_level_name(int level) {
    switch (level) {
        case MIK_LOG_ERROR:
            return "ERROR";
        case MIK_LOG_WARN:
            return "WARN";
        case MIK_LOG_INFO:
            return "INFO";
        case MIK_LOG_DEBUG:
            return "DEBUG";
        case MIK_LOG_VERBOSE:
            return "VERBOSE";
        default:
            return "?";
    }
}

/* Set the platform implementation for the runtime. Must be called before
 * MIK_NewRuntime(). If not called, a default POSIX implementation is used. */
void MIK_SetPlatform(const MIKPlatform* platform);

/* Get the current platform (returns default POSIX if none was set) */
const MIKPlatform* MIK_GetPlatform(void);

/* Default POSIX implementation */
const MIKPlatform* MIK_DefaultPOSIXPlatform(void);

#ifdef __cplusplus
}
#endif
