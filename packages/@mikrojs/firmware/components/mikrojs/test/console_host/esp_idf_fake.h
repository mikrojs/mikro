// Stand-in for every ESP-IDF header mik_serial_io.cpp includes: run.sh points
// each of those names here. The USB-Serial/JTAG driver is a model of the IDF 6.1
// one, with a simulated tick clock and a host that takes packets at a set rate.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SOC_USB_SERIAL_JTAG_SUPPORTED 1
#define USB_INT_PHY0_DM_GPIO_NUM 12
#define USB_INT_PHY0_DP_GPIO_NUM 13
#define IRAM_ATTR

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NVS_NOT_FOUND 0x1102

typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))

// ── Fake USB-Serial/JTAG driver ──────────────────────────────────────

typedef enum { USJ_SELECT_READ_NOTIF, USJ_SELECT_WRITE_NOTIF } usj_select_notif_t;
typedef void (*usj_select_notif_callback_t)(usj_select_notif_t notif, int* task_woken);

typedef struct {
    uint32_t tx_buffer_size;
    uint32_t rx_buffer_size;
} usb_serial_jtag_driver_config_t;
#define USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT() {256, 256}

typedef struct {
    uint32_t dp_pu : 1;
    uint32_t dm_pu : 1;
    uint32_t dp_pd : 1;
    uint32_t dm_pd : 1;
} usb_serial_jtag_pull_override_vals_t;

inline TickType_t g_now = 0;
inline int g_host_rate = 0;        // packets the host takes per tick; 0 = no program reading
inline size_t g_ring_cap = 0;      // TX ring size from the install config
inline size_t g_ring = 0;          // bytes queued in the TX ring
inline size_t g_fifo = 0;          // bytes in the 64-byte endpoint FIFO, not yet taken
inline size_t g_accepted = 0;      // bytes write_bytes took into the ring
inline TickType_t g_blocked = 0;   // ticks spent blocked in write_bytes
inline const char* g_rx = nullptr; // bytes the host sent, not yet read
inline usj_select_notif_callback_t g_notify = nullptr;

// The IN_EMPTY interrupt: once the FIFO is empty, move the next packet in from
// the ring and report the ring as writable.
inline void fake_isr() {
    if (g_fifo > 0 || g_ring == 0) return;
    g_fifo = g_ring < 64 ? g_ring : 64;
    g_ring -= g_fifo;
    int woken = 0;
    if (g_notify) g_notify(USJ_SELECT_WRITE_NOTIF, &woken);
}

inline void fake_tick() {
    g_now++;
    for (int i = 0; i < g_host_rate && g_fifo > 0; i++) {
        g_fifo = 0;
        fake_isr();
    }
}

inline esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t* cfg) {
    g_ring_cap = cfg->tx_buffer_size;
    g_ring = 0;
    g_fifo = 0;
    return ESP_OK;
}
inline esp_err_t usb_serial_jtag_driver_uninstall(void) {
    g_notify = nullptr;
    return ESP_OK;
}
inline void usb_serial_jtag_set_select_notif_callback(usj_select_notif_callback_t cb) {
    g_notify = cb;
}
inline bool usb_serial_jtag_is_connected(void) {
    return true;  // the computer keeps the bus up whether or not a program reads
}
inline int usb_serial_jtag_write_bytes(const void*, size_t size, uint32_t ticks_to_wait) {
    while (g_ring + size > g_ring_cap) {
        if (ticks_to_wait == 0) return 0;
        ticks_to_wait--;
        g_blocked++;
        fake_tick();
    }
    g_ring += size;
    g_accepted += size;
    fake_isr();
    return (int)size;
}
inline int usb_serial_jtag_read_bytes(void* buf, uint32_t len, uint32_t) {
    if (!g_rx) return 0;
    size_t n = strlen(g_rx);
    if (n > len) n = len;
    memcpy(buf, g_rx, n);
    g_rx = nullptr;
    return (int)n;
}
inline void usb_serial_jtag_ll_phy_enable_pull_override(
    const usb_serial_jtag_pull_override_vals_t*) {}
inline void usb_serial_jtag_ll_phy_disable_pull_override(void) {}

// ── FreeRTOS, ROM, logging ───────────────────────────────────────────

inline TickType_t xTaskGetTickCount(void) {
    return g_now;
}
inline TickType_t xTaskGetTickCountFromISR(void) {
    return g_now;
}
inline void vTaskDelay(TickType_t) {}
inline void esp_rom_delay_us(uint32_t) {}

typedef enum { ESP_LOG_NONE } esp_log_level_t;
inline void esp_log_level_set(const char*, esp_log_level_t) {}

// ── NVS: present for the helpers in the same file, never used here ───

typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
typedef enum { NVS_TYPE_STR } nvs_type_t;
typedef struct nvs_opaque_iterator_t* nvs_iterator_t;
typedef struct {
    char key[16];
} nvs_entry_info_t;
inline esp_err_t nvs_open(const char*, nvs_open_mode_t, nvs_handle_t*) {
    return ESP_FAIL;
}
inline void nvs_close(nvs_handle_t) {}
inline esp_err_t nvs_commit(nvs_handle_t) {
    return ESP_FAIL;
}
inline esp_err_t nvs_get_str(nvs_handle_t, const char*, char*, size_t*) {
    return ESP_FAIL;
}
inline esp_err_t nvs_set_str(nvs_handle_t, const char*, const char*) {
    return ESP_FAIL;
}
inline esp_err_t nvs_get_u8(nvs_handle_t, const char*, uint8_t*) {
    return ESP_FAIL;
}
inline esp_err_t nvs_set_u8(nvs_handle_t, const char*, uint8_t) {
    return ESP_FAIL;
}
inline esp_err_t nvs_erase_key(nvs_handle_t, const char*) {
    return ESP_FAIL;
}
inline esp_err_t nvs_entry_find_in_handle(nvs_handle_t, nvs_type_t, nvs_iterator_t*) {
    return ESP_FAIL;
}
inline esp_err_t nvs_entry_info(nvs_iterator_t, nvs_entry_info_t*) {
    return ESP_FAIL;
}
inline esp_err_t nvs_entry_next(nvs_iterator_t*) {
    return ESP_FAIL;
}
inline void nvs_release_iterator(nvs_iterator_t) {}
