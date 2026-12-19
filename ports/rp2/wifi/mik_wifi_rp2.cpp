/**
 * native:mikro/wifi for the Pico 2 W: the contract of the ESP32 module
 * (mik_wifi.cpp in @mikrojs/firmware) on the CYW43439 and lwIP. The driver and
 * lwIP run in their own tasks and only set s_net_changed; the loop consumer
 * reads their state under the cyw43 lock and settles promises and events from
 * the JS task. The access point runs next to the station, with a DHCP server
 * from pico-examples (dhcpserver/).
 */

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "FreeRTOS.h"
#include "pico/cyw43_arch.h"
#include "task.h"

#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/netif.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "rp2_cyw43.h"

extern "C" {
#include "dhcpserver/dhcpserver.h"
}

struct MIKWifiState;

/* Dynamic module data slot, allocated on first import */
static int mik__wifi_slot = -1;

/* Helper to access WiFi state from runtime module_data slot */
static inline MIKWifiState*& mik__wifi_st(MIKRuntime* rt) {
    return reinterpret_cast<MIKWifiState*&>(rt->module_data[mik__wifi_slot]);
}

#define MIK_WIFI_MAX_SCAN_RESULTS 20
/* The chip has no RSSI event, so a set threshold is checked this often. */
#define MIK_WIFI_RSSI_POLL_US (2 * 1000 * 1000)
/* The chip has no station events either; the list is compared this often. */
#define MIK_WIFI_AP_POLL_US (1000 * 1000)
/* One per DHCP lease. */
#define MIK_WIFI_MAX_AP_STATIONS DHCPS_MAX_IP
#define MIK_WIFI_AP_UNSUPPORTED "not supported on the Pico 2 W"

// Create a JS string from raw SSID bytes, replacing invalid UTF-8 sequences with U+FFFD.
// SSIDs are up to 32 bytes of arbitrary data per IEEE 802.11; they are not required to be UTF-8.
static JSValue mik__new_string_from_ssid(JSContext* ctx, const uint8_t* ssid, size_t max_len) {
    size_t len = strnlen(reinterpret_cast<const char*>(ssid), max_len);
    // Worst case: every byte is invalid and replaced with 3-byte U+FFFD
    char buf[32 * 3 + 1];
    size_t out = 0;

    for (size_t i = 0; i < len;) {
        uint8_t b = ssid[i];
        size_t seq_len = 0;

        if (b < 0x80) {
            seq_len = 1;
        } else if ((b & 0xE0) == 0xC0) {
            seq_len = 2;
        } else if ((b & 0xF0) == 0xE0) {
            seq_len = 3;
        } else if ((b & 0xF8) == 0xF0) {
            seq_len = 4;
        }

        bool valid = seq_len > 0 && i + seq_len <= len;
        if (valid) {
            // Verify continuation bytes
            for (size_t j = 1; j < seq_len; j++) {
                if ((ssid[i + j] & 0xC0) != 0x80) {
                    valid = false;
                    break;
                }
            }
        }
        // Reject overlong encodings and surrogates
        if (valid && seq_len == 2 && b < 0xC2) valid = false;
        if (valid && seq_len == 3) {
            uint32_t cp = ((b & 0x0F) << 12) | ((ssid[i + 1] & 0x3F) << 6) | (ssid[i + 2] & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) valid = false;
        }
        if (valid && seq_len == 4) {
            uint32_t cp = ((b & 0x07) << 18) | ((ssid[i + 1] & 0x3F) << 12) |
                          ((ssid[i + 2] & 0x3F) << 6) | (ssid[i + 3] & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF) valid = false;
        }

        if (valid) {
            memcpy(buf + out, ssid + i, seq_len);
            out += seq_len;
            i += seq_len;
        } else {
            // U+FFFD replacement character (0xEF 0xBF 0xBD)
            buf[out++] = '\xEF';
            buf[out++] = '\xBF';
            buf[out++] = '\xBD';
            i++;
        }
    }

    return JS_NewStringLen(ctx, buf, out);
}

/* ── WiFi status codes (must match JS WifiStatusCodes) ─────────────── */
enum MIKWifiStatus : uint8_t {
    MIK_WIFI_IDLE = 0,
    MIK_WIFI_NO_SSID_AVAIL = 1,
    MIK_WIFI_SCAN_COMPLETED = 2,
    MIK_WIFI_CONNECTED = 3,
    MIK_WIFI_CONNECT_FAILED = 4,
    MIK_WIFI_CONNECTION_LOST = 5,
    MIK_WIFI_DISCONNECTED = 6,
    MIK_WIFI_STOPPED = 254,
};

struct MIKWifiScanRecord {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t auth_mode;
    int16_t rssi;
};

/* ── WiFi state (attached to MIKRuntime) ───────────────────────────── */

struct MIKWifiState {
    MIKPromise connect_promise;
    bool connect_pending;
    MIKPromise scan_promise;
    bool scan_pending;
    // JS event listeners
    std::vector<JSValue> on_connect;
    std::vector<JSValue> on_disconnect;
    std::vector<JSValue> on_ap_sta_connect;
    std::vector<JSValue> on_ap_sta_disconnect;
    std::vector<JSValue> on_rssi_low;
    int32_t rssi_threshold;
};

static void mik__wifi_dispatch(JSContext* ctx, std::vector<JSValue>& listeners, JSValue arg);
static void mik__wifi_ap_drop_stations(JSContext* ctx);

/* ── Global WiFi state (singleton — one STA interface) ─────────────── */

static bool s_wifi_started = false;
static bool s_country_configured = false;
static char s_country[3] = "";
static MIKWifiStatus s_wifi_status = MIK_WIFI_STOPPED;
static uint32_t s_power_save = CYW43_DEFAULT_PM;
/* The netif keeps a pointer to this. */
static char s_hostname[64] = "";

/* Set by lwIP (under the cyw43 lock) when the STA link or address changes. */
static std::atomic<bool> s_net_changed{false};
static netif_ext_callback_t s_netif_callback;
static bool s_netif_callback_added = false;
/* What the consumer last reported to JS. */
static bool s_link_up = false;
static uint32_t s_ip_reported = 0;

/* From ipConfig(); applied whenever the interface comes up. */
static bool s_static_ip = false;
static bool s_static_dns = false;
static ip4_addr_t s_static_addr, s_static_netmask, s_static_gw, s_static_dns_addr;

/* Filled by the driver task under the cyw43 lock while a scan runs. */
static MIKWifiScanRecord* s_scan_records = nullptr;
static int s_scan_count = 0;
static int s_scan_channel = 0;

static bool s_rssi_armed = false;
static int64_t s_rssi_next_poll_us = 0;

static bool s_ap_active = false;
static dhcp_server_t s_dhcp_server;
/* The stations JS last heard about. */
static uint8_t s_ap_macs[MIK_WIFI_MAX_AP_STATIONS * 6];
static int s_ap_mac_count = 0;
static int64_t s_ap_next_poll_us = 0;

static void mik__format_mac(char* buf, size_t buf_len, const uint8_t* mac) {
    snprintf(buf, buf_len, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4],
             mac[5]);
}

static struct netif* mik__wifi_netif(void) {
    return &cyw43_state.netif[CYW43_ITF_STA];
}

static bool mik__mac_in(const uint8_t* mac, const uint8_t* macs, int count) {
    for (int i = 0; i < count; i++) {
        if (memcmp(mac, macs + i * 6, 6) == 0) return true;
    }
    return false;
}

static void mik__wifi_netif_event(struct netif* netif, netif_nsc_reason_t reason,
                                  const netif_ext_callback_args_t* args) {
    if (netif == mik__wifi_netif()) s_net_changed = true;
}

/* Shape the device's stored name into an RFC 1123 hostname label: extract the
 * name from the `[rev, name]` JSON pair, lowercase it, map anything outside
 * [a-z0-9] to `-`, collapse runs, trim hyphens at both ends, cap at 63 chars.
 * Returns false when no usable label comes out. */
static bool mik__wifi_hostname_from_device_name(char* out, size_t out_size) {
    const MIKPlatform* platform = MIK_GetPlatform();
    if (!platform->get_device_name) return false;
    const char* pair = platform->get_device_name();
    if (!pair) return false;
    const char* p = strchr(pair, '"');
    if (!p) return false;
    size_t n = 0;
    for (p++; *p != '\0' && *p != '"'; p++) {
        /* CLI-validated names contain no escapes; a backslash means this pair
         * came from somewhere else, so don't guess at decoding it. */
        if (*p == '\\') return false;
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) c = '-';
        if (c == '-' && (n == 0 || out[n - 1] == '-')) continue;
        if (n >= 63 || n + 1 >= out_size) break;
        out[n++] = c;
    }
    while (n > 0 && out[n - 1] == '-') n--;
    if (n == 0) return false;
    out[n] = '\0';
    return true;
}

/* Pick the DHCP hostname for the STA netif: configured `wifi.hostname` from
 * mikro.config.json takes priority, then the device's stored name (shaped into
 * a valid hostname label); otherwise default to `mikrojs-<device-id>`. The
 * netif gets it when the radio starts. */
static void mik__wifi_pick_hostname(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik_rt && mik_rt->config.wifi_hostname[0] != '\0') {
        snprintf(s_hostname, sizeof(s_hostname), "%s", mik_rt->config.wifi_hostname);
        return;
    }
    if (mik__wifi_hostname_from_device_name(s_hostname, sizeof(s_hostname))) return;
    const char* dev_id = MIK_GetPlatform()->get_device_id();
    if (dev_id && dev_id[0]) {
        snprintf(s_hostname, sizeof(s_hostname), "mikrojs-%s", dev_id);
    } else {
        s_hostname[0] = '\0';
    }
}

/* Call with the cyw43 lock held. */
static void mik__wifi_apply_static_ip(struct netif* n) {
    dhcp_stop(n);
    netif_set_addr(n, &s_static_addr, &s_static_netmask, &s_static_gw);
    if (s_static_dns) {
        ip_addr_t dns;
        ip_addr_copy_from_ip4(dns, s_static_dns_addr);
        dns_setserver(0, &dns);
    }
}

/* Try to auto-configure the WiFi country from mikro.config.json.
 * Returns true if country is configured (either already set or
 * successfully auto-configured from config). */
static bool mik__wifi_try_auto_country(JSContext* ctx) {
    if (s_country_configured) return true;

    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (!mik_rt || mik_rt->config.wifi_country[0] == '\0') return false;

    memcpy(s_country, mik_rt->config.wifi_country, 2);
    s_country[2] = '\0';
    s_country_configured = true;
    return true;
}

/* "01" is the ESP-IDF world-safe code; the chip's is "XX". */
static uint32_t mik__wifi_country_code(void) {
    if (!s_country_configured || strcmp(s_country, "01") == 0) return CYW43_COUNTRY_WORLDWIDE;
    return CYW43_COUNTRY(s_country[0], s_country[1], 0);
}

/* Bring the STA interface up. Deferred until connect(), scan() or a TX power
 * call, so the chip stays off until then. Returns a PICO_ERROR_* code. */
static int mik__wifi_ensure_started(JSContext* ctx) {
    if (s_wifi_started) return PICO_OK;
    /* The chip takes its country only here; connect({txPower}) gets here first. */
    mik__wifi_try_auto_country(ctx);
    int err = mik__rp2_cyw43_ensure(MIK_RP2_CYW43_WIFI);
    if (err != PICO_OK) return err;

    /* set_up reports nothing; the STA bit says whether the radio came up. */
    mik__rp2_cyw43_clear_reason();
    cyw43_wifi_set_up(&cyw43_state, CYW43_ITF_STA, true, mik__wifi_country_code());
    cyw43_arch_lwip_begin();
    bool up = cyw43_state.itf_state & (1 << CYW43_ITF_STA);
    if (up) {
        struct netif* n = mik__wifi_netif();
        if (s_hostname[0] != '\0') netif_set_hostname(n, s_hostname);
        if (!s_netif_callback_added) {
            netif_add_ext_callback(&s_netif_callback, mik__wifi_netif_event);
            s_netif_callback_added = true;
        }
        if (s_static_ip) mik__wifi_apply_static_ip(n);
    }
    cyw43_arch_lwip_end();
    if (!up) {
        mik__rp2_cyw43_release(MIK_RP2_CYW43_WIFI);
        return PICO_ERROR_IO;
    }
    cyw43_wifi_pm(&cyw43_state, s_power_save);

    s_wifi_started = true;
    s_wifi_status = MIK_WIFI_IDLE;
    mik__rp2_cyw43_clear_reason();
    return PICO_OK;
}

/* ── Auth mode mapping ─────────────────────────────────────────────── */

/* The driver reports bits: 4 RSN (WPA2 or WPA3), 2 WPA, 1 privacy. It cannot
 * tell WPA3 from WPA2, so both read as "wpa2-psk". */
static const char* mik__authmode_str(uint8_t mode) {
    if (mode == 0) return "open";
    if ((mode & 6) == 4) return "wpa2-psk";
    return "unknown";
}

/* ── JS class ──────────────────────────────────────────────────────── */

static JSClassID mik_wifi_class_id;

static JSClassDef mik_wifi_classdef = {
    .class_name = "Wifi",
    .finalizer = nullptr,
    .gc_mark = nullptr,
    .call = nullptr,
    .exotic = nullptr,
};

/* Touches no hardware: the chip starts on the first call that needs it. */
static JSValue mik__wifi_constructor(JSContext* ctx, JSValue new_target, int argc, JSValue* argv) {
    mik__wifi_pick_hostname(ctx);
    return JS_NewObjectClass(ctx, mik_wifi_class_id);
}

static JSValue mik__wifi_connect(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!mik__wifi_try_auto_country(ctx)) {
        return mik__result_err_tag(ctx, "CountryNotSet");
    }

    int start_err = mik__wifi_ensure_started(ctx);
    if (start_err != PICO_OK) {
        return mik__result_err_named(ctx, "StartFailed", "Failed to start WiFi radio: %s",
                                     mik__rp2_cyw43_strerror(start_err));
    }

    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__wifi_st(mik_rt));

    if (mik__wifi_st(mik_rt)->connect_pending) {
        return mik__result_err_tag(ctx, "ConnectInProgress");
    }

    size_t ssid_len = 0;
    const char* ssid = JS_ToCStringLen(ctx, &ssid_len, argv[0]);
    if (!ssid) return JS_EXCEPTION;
    size_t pass_len = 0;
    const char* pass = JS_ToCStringLen(ctx, &pass_len, argv[1]);
    if (!pass) {
        JS_FreeCString(ctx, ssid);
        return JS_EXCEPTION;
    }
    /* A cut value would never match, so refuse it before dropping a live link. */
    if (ssid_len > 32 || pass_len > 64) {
        JS_FreeCString(ctx, ssid);
        JS_FreeCString(ctx, pass);
        if (ssid_len > 32) {
            return mik__result_err_named(ctx, "ConfigFailed", "SSID is %u bytes, the limit is %u",
                                         (unsigned)ssid_len, 32u);
        }
        return mik__result_err_named(ctx, "ConfigFailed", "password is %u bytes, the limit is %u",
                                     (unsigned)pass_len, 64u);
    }

    /* A join on a live link would leave the old address in place, and the
     * promise could settle on it. Drop the link first, as ESP32 does. */
    if (s_link_up) {
        cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
        cyw43_arch_lwip_begin();
        netif_set_link_down(mik__wifi_netif());
        cyw43_arch_lwip_end();
        /* The chip confirms the leave with an event that clears the join
         * state. Handled after the join below, it would wipe the join's
         * progress and the link would never come up, so wait for it (1 s max). */
        for (int i = 0; i < 100; i++) {
            if (cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_DOWN) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    /* WPA2-PSK also joins WPA2/WPA3 transition networks. */
    uint32_t auth = pass_len == 0 ? CYW43_AUTH_OPEN : CYW43_AUTH_WPA2_AES_PSK;
    mik__rp2_cyw43_clear_reason();
    int err = cyw43_wifi_join(&cyw43_state, ssid_len, reinterpret_cast<const uint8_t*>(ssid),
                              pass_len, reinterpret_cast<const uint8_t*>(pass), auth, nullptr,
                              CYW43_CHANNEL_NONE);

    JS_FreeCString(ctx, ssid);
    JS_FreeCString(ctx, pass);

    if (err != PICO_OK) {
        return mik__result_err_named(ctx, "ConnectFailed",
                                     "Failed to initiate WiFi connection: %s",
                                     mik__rp2_cyw43_strerror(err));
    }

    // Resolved when the link has an address, or with an error Result on failure
    JSValue promise = MIK_InitPromise(ctx, &mik__wifi_st(mik_rt)->connect_promise);
    mik__wifi_st(mik_rt)->connect_pending = true;
    return mik__result_ok(ctx, promise);
}

/* Drop the scan buffer; the lock keeps the driver task from writing to it. */
static void mik__wifi_free_scan_records(void) {
    cyw43_arch_lwip_begin();
    MIKWifiScanRecord* records = s_scan_records;
    s_scan_records = nullptr;
    cyw43_arch_lwip_end();
    free(records);
}

/* Stop the access point and its DHCP server. Station events are the caller's. */
static void mik__wifi_ap_teardown(void) {
    if (!s_ap_active) return;
    cyw43_arch_lwip_begin();
    dhcp_server_deinit(&s_dhcp_server);
    cyw43_arch_lwip_end();
    cyw43_arch_disable_ap_mode();
    s_ap_active = false;
    s_ap_mac_count = 0;
}

/* Take the STA interface down and let the chip power off, unless the LED
 * still uses it. Shared by disconnect({shutdown:true}) and runtime teardown.
 * Safe to call when the radio is already down. */
static void mik__wifi_radio_teardown(void) {
    mik__wifi_ap_teardown();
    if (s_wifi_started) {
        if (s_scan_records) mik__wifi_free_scan_records();
        cyw43_arch_lwip_begin();
        cyw43_arch_disable_sta_mode();
        cyw43_arch_lwip_end();
        s_wifi_started = false;
    }
    mik__rp2_cyw43_release(MIK_RP2_CYW43_WIFI);
    s_wifi_status = MIK_WIFI_STOPPED;
    s_link_up = false;
    s_ip_reported = 0;
    s_net_changed = false;
}

static JSValue mik__wifi_disconnect(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    bool shutdown = argc < 1 || JS_IsUndefined(argv[0]) || JS_ToBool(ctx, argv[0]);

    mik__rp2_cyw43_clear_reason();
    int err = s_wifi_started ? cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA)
                             : PICO_ERROR_PRECONDITION_NOT_MET;
    /* When shutting down we proceed to teardown even if the radio was never
     * started, so a plain disconnect() reliably powers things down. */
    if (err != PICO_OK && !shutdown) {
        return mik__result_err_named(ctx, "DisconnectFailed", "Failed to disconnect from WiFi: %s",
                                     s_wifi_started ? mik__rp2_cyw43_strerror(err)
                                                    : "WiFi is not started");
    }

    /* The leave clears the join state, so the consumer would never settle a
     * connect in flight; settle it here. Teardown likewise for a scan. */
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    MIKWifiState* state = mik_rt ? mik__wifi_st(mik_rt) : nullptr;
    if (state && state->connect_pending) {
        JSValue result = mik__result_err_named(ctx, "ConnectFailed",
                                               "WiFi disconnected before connecting");
        MIK_ResolvePromise(ctx, &state->connect_promise, 1, &result);
        state->connect_pending = false;
    }
    if (shutdown) {
        if (state && state->scan_pending) {
            JSValue result = mik__result_err_named(ctx, "ScanFailed",
                                                   "WiFi shut down during scan");
            MIK_ResolvePromise(ctx, &state->scan_promise, 1, &result);
            state->scan_pending = false;
        }
        mik__wifi_ap_drop_stations(ctx);
        mik__wifi_radio_teardown();
    }
    return mik__result_ok_void(ctx);
}

static JSValue mik__wifi_rssi(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!s_link_up) {
        return mik__result_err_named(ctx, "GetFailed", "Failed to get AP info for RSSI: %s",
                                     "not connected");
    }
    int32_t rssi = 0;
    mik__rp2_cyw43_clear_reason();
    int err = cyw43_wifi_get_rssi(&cyw43_state, &rssi);
    if (err != PICO_OK) {
        return mik__result_err_named(ctx, "GetFailed", "Failed to get AP info for RSSI: %s",
                                     mik__rp2_cyw43_strerror(err));
    }
    return mik__result_ok(ctx, JS_NewInt32(ctx, rssi));
}

static JSValue mik__wifi_ip(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!s_wifi_started) {
        return JS_NewString(ctx, "0.0.0.0");
    }

    cyw43_arch_lwip_begin();
    struct netif* n = mik__wifi_netif();
    ip4_addr_t ip = *netif_ip4_addr(n);
    bool link_up = netif_is_link_up(n);
    cyw43_arch_lwip_end();

    char ip_str[16] = "0.0.0.0";
    if (link_up) ip4addr_ntoa_r(&ip, ip_str, sizeof(ip_str));
    return JS_NewString(ctx, ip_str);
}

static JSValue mik__wifi_status(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    return JS_NewInt32(ctx, s_wifi_status);
}

/* Runs in the driver task with the cyw43 lock held, once per result. The chip
 * reports an access point several times; keep one entry per BSSID. */
static int mik__wifi_scan_result(void* env, const cyw43_ev_scan_result_t* result) {
    if (!s_scan_records) return 0;
    if (s_scan_channel != 0 && result->channel != s_scan_channel) return 0;
    for (int i = 0; i < s_scan_count; i++) {
        MIKWifiScanRecord& seen = s_scan_records[i];
        if (memcmp(seen.bssid, result->bssid, 6) == 0) {
            if (result->rssi > seen.rssi) seen.rssi = result->rssi;
            return 0;
        }
    }
    int slot = s_scan_count;
    if (slot == MIK_WIFI_MAX_SCAN_RESULTS) {
        /* Full: replace the weakest entry if this one is stronger. */
        slot = 0;
        for (int i = 1; i < s_scan_count; i++) {
            if (s_scan_records[i].rssi < s_scan_records[slot].rssi) slot = i;
        }
        if (result->rssi <= s_scan_records[slot].rssi) return 0;
    } else {
        s_scan_count++;
    }
    MIKWifiScanRecord& rec = s_scan_records[slot];
    rec.ssid_len = result->ssid_len > 32 ? 32 : result->ssid_len;
    memset(rec.ssid, 0, sizeof(rec.ssid));
    memcpy(rec.ssid, result->ssid, rec.ssid_len);
    memcpy(rec.bssid, result->bssid, 6);
    rec.channel = static_cast<uint8_t>(result->channel);
    rec.auth_mode = result->auth_mode;
    rec.rssi = result->rssi;
    return 0;
}

static JSValue mik__wifi_scan(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!mik__wifi_try_auto_country(ctx)) {
        return mik__result_err_tag(ctx, "CountryNotSet");
    }

    int start_err = mik__wifi_ensure_started(ctx);
    if (start_err != PICO_OK) {
        return mik__result_err_named(ctx, "StartFailed", "Failed to start WiFi radio: %s",
                                     mik__rp2_cyw43_strerror(start_err));
    }

    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__wifi_st(mik_rt));

    if (mik__wifi_st(mik_rt)->scan_pending) {
        return mik__result_err_tag(ctx, "ScanInProgress");
    }

    cyw43_wifi_scan_options_t scan_options = {};
    int channel = 0;

    // Parse optional scan filter options
    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValue opts = argv[0];

        JSValue ssid_val = JS_GetPropertyStr(ctx, opts, "ssid");
        if (JS_IsException(ssid_val)) return JS_EXCEPTION;
        if (JS_IsString(ssid_val)) {
            size_t len = 0;
            const char* ssid_str = JS_ToCStringLen(ctx, &len, ssid_val);
            if (ssid_str) {
                scan_options.ssid_len = len > 32 ? 32 : len;
                memcpy(scan_options.ssid, ssid_str, scan_options.ssid_len);
                JS_FreeCString(ctx, ssid_str);
            }
        }
        JS_FreeValue(ctx, ssid_val);

        /* The chip scans every channel; results from others are dropped. */
        JSValue ch_val = JS_GetPropertyStr(ctx, opts, "channel");
        if (JS_IsException(ch_val)) return JS_EXCEPTION;
        if (JS_IsNumber(ch_val)) {
            int32_t ch;
            JS_ToInt32(ctx, &ch, ch_val);
            channel = ch;
        }
        JS_FreeValue(ctx, ch_val);

        JSValue passive_val = JS_GetPropertyStr(ctx, opts, "passive");
        if (JS_IsException(passive_val)) return JS_EXCEPTION;
        if (JS_ToBool(ctx, passive_val)) {
            scan_options.scan_type = 1;
        }
        JS_FreeValue(ctx, passive_val);
    }

    auto* records = static_cast<MIKWifiScanRecord*>(
        calloc(MIK_WIFI_MAX_SCAN_RESULTS, sizeof(MIKWifiScanRecord)));
    if (!records) {
        return mik__result_err_named(ctx, "ScanFailed",
                                     "Failed to allocate memory for scan results");
    }
    cyw43_arch_lwip_begin();
    s_scan_records = records;
    s_scan_count = 0;
    s_scan_channel = channel;
    cyw43_arch_lwip_end();

    mik__rp2_cyw43_clear_reason();
    int err = cyw43_wifi_scan(&cyw43_state, &scan_options, nullptr, mik__wifi_scan_result);
    if (err != PICO_OK) {
        mik__wifi_free_scan_records();
        return mik__result_err_named(ctx, "ScanFailed", "Failed to start WiFi scan: %s",
                                     mik__rp2_cyw43_strerror(err));
    }

    JSValue promise = MIK_InitPromise(ctx, &mik__wifi_st(mik_rt)->scan_promise);
    mik__wifi_st(mik_rt)->scan_pending = true;
    return mik__result_ok(ctx, promise);
}

static JSValue mik__wifi_on(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__wifi_st(mik_rt));

    const char* event_name = JS_ToCString(ctx, argv[0]);
    if (!event_name) return JS_EXCEPTION;

    JSValue func = argv[1];
    if (!JS_IsFunction(ctx, func)) {
        JS_FreeCString(ctx, event_name);
        return JS_ThrowTypeError(ctx, "expected argument 2 to be a function");
    }

    if (strcmp(event_name, "connect") == 0) {
        mik__wifi_st(mik_rt)->on_connect.push_back(JS_DupValue(ctx, func));
    } else if (strcmp(event_name, "disconnect") == 0) {
        mik__wifi_st(mik_rt)->on_disconnect.push_back(JS_DupValue(ctx, func));
    } else if (strcmp(event_name, "station-connect") == 0) {
        mik__wifi_st(mik_rt)->on_ap_sta_connect.push_back(JS_DupValue(ctx, func));
    } else if (strcmp(event_name, "station-disconnect") == 0) {
        mik__wifi_st(mik_rt)->on_ap_sta_disconnect.push_back(JS_DupValue(ctx, func));
    } else if (strcmp(event_name, "rssi-low") == 0) {
        mik__wifi_st(mik_rt)->on_rssi_low.push_back(JS_DupValue(ctx, func));
    }

    JS_FreeCString(ctx, event_name);
    return JS_UNDEFINED;
}

static JSValue mik__wifi_off(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__wifi_st(mik_rt));

    const char* event_name = JS_ToCString(ctx, argv[0]);
    if (!event_name) return JS_EXCEPTION;

    JSValue func = argv[1];
    std::vector<JSValue>* listeners = nullptr;

    if (strcmp(event_name, "connect") == 0) {
        listeners = &mik__wifi_st(mik_rt)->on_connect;
    } else if (strcmp(event_name, "disconnect") == 0) {
        listeners = &mik__wifi_st(mik_rt)->on_disconnect;
    } else if (strcmp(event_name, "station-connect") == 0) {
        listeners = &mik__wifi_st(mik_rt)->on_ap_sta_connect;
    } else if (strcmp(event_name, "station-disconnect") == 0) {
        listeners = &mik__wifi_st(mik_rt)->on_ap_sta_disconnect;
    } else if (strcmp(event_name, "rssi-low") == 0) {
        listeners = &mik__wifi_st(mik_rt)->on_rssi_low;
    }

    JS_FreeCString(ctx, event_name);

    if (listeners) {
        for (auto it = listeners->begin(); it != listeners->end(); ++it) {
            if (JS_IsSameValue(ctx, *it, func)) {
                JS_FreeValue(ctx, *it);
                listeners->erase(it);
                break;
            }
        }
    }

    return JS_UNDEFINED;
}

/* ── Phase 4: Network configuration ───────────────────────────────── */

/* The MAC lives in the chip's OTP, so this powers the chip up. */
static JSValue mik__wifi_mac(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int err = mik__rp2_cyw43_ensure(MIK_RP2_CYW43_WIFI);
    if (err != PICO_OK) {
        return mik__result_err_named(ctx, "GetFailed", "Failed to get WiFi MAC address: %s",
                                     mik__rp2_cyw43_strerror(err));
    }
    char mac_str[18];
    mik__format_mac(mac_str, sizeof(mac_str), cyw43_state.mac);
    return mik__result_ok(ctx, JS_NewString(ctx, mac_str));
}

static JSValue mik__wifi_get_hostname(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (s_hostname[0] == '\0') {
        return JS_UNDEFINED;
    }
    return JS_NewString(ctx, s_hostname);
}

static JSValue mik__wifi_get_ip_config(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    ip4_addr_t ip = {}, netmask = {}, gw = {}, dns = {};
    if (s_wifi_started) {
        cyw43_arch_lwip_begin();
        struct netif* n = mik__wifi_netif();
        ip = *netif_ip4_addr(n);
        netmask = *netif_ip4_netmask(n);
        gw = *netif_ip4_gw(n);
        dns = *ip_2_ip4(dns_getserver(0));
        cyw43_arch_lwip_end();
    }

    char ip_str[16], netmask_str[16], gw_str[16], dns_str[16];
    ip4addr_ntoa_r(&ip, ip_str, sizeof(ip_str));
    ip4addr_ntoa_r(&netmask, netmask_str, sizeof(netmask_str));
    ip4addr_ntoa_r(&gw, gw_str, sizeof(gw_str));
    ip4addr_ntoa_r(&dns, dns_str, sizeof(dns_str));

    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "ip", JS_NewString(ctx, ip_str));
    JS_SetPropertyStr(ctx, obj, "netmask", JS_NewString(ctx, netmask_str));
    JS_SetPropertyStr(ctx, obj, "gateway", JS_NewString(ctx, gw_str));
    JS_SetPropertyStr(ctx, obj, "dns", JS_NewString(ctx, dns_str));
    return mik__result_ok(ctx, obj);
}

/* Parses opts[name] into *addr; a missing or bad address leaves 0.0.0.0.
 * Returns false with an exception pending. */
static bool mik__wifi_ip_option(JSContext* ctx, JSValue opts, const char* name,
                                ip4_addr_t* addr) {
    ip4_addr_set_zero(addr);
    JSValue val = JS_GetPropertyStr(ctx, opts, name);
    const char* str = JS_ToCString(ctx, val);
    JS_FreeValue(ctx, val);
    if (!str) return false;
    ip4addr_aton(str, addr);
    JS_FreeCString(ctx, str);
    return true;
}

/* Takes effect now when the radio is up, otherwise when it starts. */
static JSValue mik__wifi_set_ip_config(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    JSValue opts = argv[0];

    // Check for dhcp: true
    JSValue dhcp_val = JS_GetPropertyStr(ctx, opts, "dhcp");
    if (JS_IsException(dhcp_val)) return JS_EXCEPTION;
    bool dhcp = JS_ToBool(ctx, dhcp_val);
    JS_FreeValue(ctx, dhcp_val);
    if (dhcp) {
        s_static_ip = false;
        if (s_wifi_started) {
            cyw43_arch_lwip_begin();
            dhcp_start(mik__wifi_netif());
            cyw43_arch_lwip_end();
        }
        return mik__result_ok_void(ctx);
    }

    /* Read everything first, since a read can throw. */
    ip4_addr_t addr, netmask, gw, dns_addr;
    if (!mik__wifi_ip_option(ctx, opts, "ip", &addr) ||
        !mik__wifi_ip_option(ctx, opts, "netmask", &netmask) ||
        !mik__wifi_ip_option(ctx, opts, "gateway", &gw)) {
        return JS_EXCEPTION;
    }

    // Set DNS if provided
    JSValue dns_val = JS_GetPropertyStr(ctx, opts, "dns");
    if (JS_IsException(dns_val)) return JS_EXCEPTION;
    bool has_dns = JS_IsString(dns_val);
    JS_FreeValue(ctx, dns_val);
    if (has_dns && !mik__wifi_ip_option(ctx, opts, "dns", &dns_addr)) return JS_EXCEPTION;

    s_static_addr = addr;
    s_static_netmask = netmask;
    s_static_gw = gw;
    s_static_dns = has_dns;
    if (has_dns) s_static_dns_addr = dns_addr;
    s_static_ip = true;
    if (s_wifi_started) {
        cyw43_arch_lwip_begin();
        mik__wifi_apply_static_ip(mik__wifi_netif());
        cyw43_arch_lwip_end();
    }
    return mik__result_ok_void(ctx);
}

/* ── Phase 5: Access Point mode ────────────────────────────────────── */

static JSValue mik__wifi_new_station(JSContext* ctx, const uint8_t* mac) {
    char mac_str[18];
    mik__format_mac(mac_str, sizeof(mac_str), mac);
    JSValue info = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, info, "mac", JS_NewString(ctx, mac_str));
    return info;
}

/* Tell JS about the stations it still thinks are connected, then forget them. */
static void mik__wifi_ap_drop_stations(JSContext* ctx) {
    uint8_t macs[sizeof(s_ap_macs)];
    int count = s_ap_mac_count;
    memcpy(macs, s_ap_macs, count * 6);
    s_ap_mac_count = 0;
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    MIKWifiState* state = mik_rt ? mik__wifi_st(mik_rt) : nullptr;
    if (!state) return;
    for (int i = 0; i < count; i++) {
        mik__wifi_dispatch(ctx, state->on_ap_sta_disconnect,
                           mik__wifi_new_station(ctx, macs + i * 6));
    }
}

/* Same strings as the ESP32; an unknown one means WPA2. */
static uint32_t mik__authmode_from_str(const char* str) {
    if (strcmp(str, "open") == 0) return CYW43_AUTH_OPEN;
    if (strcmp(str, "wpa3-psk") == 0) return CYW43_AUTH_WPA3_SAE_AES_PSK;
    if (strcmp(str, "wpa2-wpa3-psk") == 0) return CYW43_AUTH_WPA3_WPA2_AES_PSK;
    return CYW43_AUTH_WPA2_AES_PSK;
}

/* Runs next to the station interface, like the ESP32's APSTA mode, at the
 * driver's address 192.168.4.1. Starting again applies the new options. */
static JSValue mik__wifi_ap_start(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!mik__wifi_try_auto_country(ctx)) {
        return mik__result_err_tag(ctx, "CountryNotSet");
    }
    JSValue opts = argv[0];

    JSValue hidden_val = JS_GetPropertyStr(ctx, opts, "hidden");
    if (JS_IsException(hidden_val)) return JS_EXCEPTION;
    bool hidden = JS_ToBool(ctx, hidden_val);
    JS_FreeValue(ctx, hidden_val);
    if (hidden) {
        return mik__result_err_named(ctx, "ConfigFailed",
                                     "Failed to set WiFi AP config: hidden networks are %s",
                                     MIK_WIFI_AP_UNSUPPORTED);
    }

    int32_t channel = 1;
    JSValue ch_val = JS_GetPropertyStr(ctx, opts, "channel");
    if (JS_IsException(ch_val)) return JS_EXCEPTION;
    if (JS_IsNumber(ch_val)) JS_ToInt32(ctx, &channel, ch_val);
    JS_FreeValue(ctx, ch_val);

    uint32_t auth = CYW43_AUTH_OPEN;
    size_t pass_len = 0;
    const char* pass = nullptr;
    JSValue pass_val = JS_GetPropertyStr(ctx, opts, "passphrase");
    if (JS_IsException(pass_val)) return JS_EXCEPTION;
    if (JS_IsString(pass_val)) {
        pass = JS_ToCStringLen(ctx, &pass_len, pass_val);
        if (!pass) {
            JS_FreeValue(ctx, pass_val);
            return JS_EXCEPTION;
        }
        if (pass_len > 0) auth = CYW43_AUTH_WPA2_AES_PSK;
    }
    JS_FreeValue(ctx, pass_val);
    JSValue auth_val = JS_GetPropertyStr(ctx, opts, "authMode");
    if (JS_IsException(auth_val)) {
        if (pass) JS_FreeCString(ctx, pass);
        return JS_EXCEPTION;
    }
    if (JS_IsString(auth_val)) {
        const char* auth_str = JS_ToCString(ctx, auth_val);
        if (auth_str) {
            auth = mik__authmode_from_str(auth_str);
            JS_FreeCString(ctx, auth_str);
        }
    }
    JS_FreeValue(ctx, auth_val);
    if (pass_len > 64) {
        JS_FreeCString(ctx, pass);
        return mik__result_err_named(ctx, "ApStartFailed",
                                     "passphrase is %u bytes, the limit is %u",
                                     (unsigned)pass_len, 64u);
    }
    /* ESP32 reports a short passphrase from its config call, as ConfigFailed. */
    if (auth != CYW43_AUTH_OPEN && pass_len < 8) {
        if (pass) JS_FreeCString(ctx, pass);
        return mik__result_err_named(ctx, "ConfigFailed",
                                     "Failed to set WiFi AP config: %s",
                                     "the passphrase must be 8 to 64 characters");
    }

    size_t ssid_len = 0;
    JSValue ssid_val = JS_GetPropertyStr(ctx, opts, "ssid");
    if (JS_IsException(ssid_val)) {
        if (pass) JS_FreeCString(ctx, pass);
        return JS_EXCEPTION;
    }
    const char* ssid = JS_ToCStringLen(ctx, &ssid_len, ssid_val);
    JS_FreeValue(ctx, ssid_val);
    if (!ssid) {
        if (pass) JS_FreeCString(ctx, pass);
        return JS_EXCEPTION;
    }
    if (ssid_len > 32) {
        JS_FreeCString(ctx, ssid);
        if (pass) JS_FreeCString(ctx, pass);
        return mik__result_err_named(ctx, "ApStartFailed", "SSID is %u bytes, the limit is %u",
                                     (unsigned)ssid_len, 32u);
    }

    int err = mik__wifi_ensure_started(ctx);
    if (err != PICO_OK) {
        JS_FreeCString(ctx, ssid);
        if (pass) JS_FreeCString(ctx, pass);
        return mik__result_err_named(ctx, "StartFailed", "Failed to start WiFi radio: %s",
                                     mik__rp2_cyw43_strerror(err));
    }
    if (s_ap_active) {
        mik__wifi_ap_drop_stations(ctx);
        mik__wifi_ap_teardown();
    }

    cyw43_wifi_ap_set_ssid(&cyw43_state, ssid_len, reinterpret_cast<const uint8_t*>(ssid));
    if (auth != CYW43_AUTH_OPEN) {
        cyw43_wifi_ap_set_password(&cyw43_state, pass_len,
                                   reinterpret_cast<const uint8_t*>(pass));
    }
    cyw43_wifi_ap_set_auth(&cyw43_state, auth);
    cyw43_wifi_ap_set_channel(&cyw43_state, static_cast<uint32_t>(channel));
    JS_FreeCString(ctx, ssid);
    if (pass) JS_FreeCString(ctx, pass);

    /* set_up reports nothing; the AP bit says whether it came up. */
    mik__rp2_cyw43_clear_reason();
    cyw43_wifi_set_up(&cyw43_state, CYW43_ITF_AP, true, mik__wifi_country_code());
    cyw43_arch_lwip_begin();
    bool up = cyw43_state.itf_state & (1 << CYW43_ITF_AP);
    if (up) {
        struct netif* ap = &cyw43_state.netif[CYW43_ITF_AP];
        /* The driver makes the AP netif the default route, which would send
         * internet traffic to the AP's clients instead of the station link. */
        netif_set_default(mik__wifi_netif());
        ip_addr_t ip, netmask;
        ip_addr_copy_from_ip4(ip, *netif_ip4_addr(ap));
        ip_addr_copy_from_ip4(netmask, *netif_ip4_netmask(ap));
        dhcp_server_init(&s_dhcp_server, ap, &ip, &netmask);
    }
    cyw43_arch_lwip_end();
    if (!up) {
        return mik__result_err_named(ctx, "ApStartFailed", "Failed to start the access point: %s",
                                     mik__rp2_cyw43_strerror(PICO_ERROR_IO));
    }
    s_ap_active = true;
    s_ap_mac_count = 0;
    s_ap_next_poll_us = 0;
    return mik__result_ok_void(ctx);
}

static JSValue mik__wifi_ap_stop(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    mik__wifi_ap_drop_stations(ctx);
    mik__wifi_ap_teardown();
    return mik__result_ok_void(ctx);
}

static JSValue mik__wifi_ap_is_active(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    return JS_NewBool(ctx, s_ap_active);
}

static JSValue mik__wifi_ap_ip(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!s_ap_active) return JS_UNDEFINED;
    cyw43_arch_lwip_begin();
    ip4_addr_t ip = *netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_AP]);
    cyw43_arch_lwip_end();
    char ip_str[16];
    ip4addr_ntoa_r(&ip, ip_str, sizeof(ip_str));
    return JS_NewString(ctx, ip_str);
}

static JSValue mik__wifi_ap_stations(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    JSValue arr = JS_NewArray(ctx);
    if (!s_ap_active) return arr;
    uint8_t macs[sizeof(s_ap_macs)];
    int count = MIK_WIFI_MAX_AP_STATIONS;
    cyw43_wifi_ap_get_stas(&cyw43_state, &count, macs);
    for (int i = 0; i < count; i++) {
        JSValue obj = mik__wifi_new_station(ctx, macs + i * 6);
        /* The chip's firmware answers no per-station signal query. */
        JS_SetPropertyStr(ctx, obj, "rssi", JS_NewInt32(ctx, 0));
        JS_SetPropertyUint32(ctx, arr, i, obj);
    }
    return arr;
}

/* ── Phase 6: Power management & misc ──────────────────────────────── */

static JSValue mik__wifi_get_power_save(JSContext* ctx, JSValue this_val, int argc,
                                        JSValue* argv) {
    if (s_power_save == CYW43_NONE_PM) return JS_NewString(ctx, "none");
    if (s_power_save == CYW43_AGGRESSIVE_PM) return JS_NewString(ctx, "max");
    return JS_NewString(ctx, "min");
}

/* Takes effect now when the radio is up, otherwise when it starts. */
static JSValue mik__wifi_set_power_save(JSContext* ctx, JSValue this_val, int argc,
                                        JSValue* argv) {
    const char* mode = JS_ToCString(ctx, argv[0]);
    if (!mode) return JS_EXCEPTION;

    uint32_t pm = CYW43_NONE_PM;
    if (strcmp(mode, "min") == 0) {
        pm = CYW43_PERFORMANCE_PM;
    } else if (strcmp(mode, "max") == 0) {
        pm = CYW43_AGGRESSIVE_PM;
    }
    JS_FreeCString(ctx, mode);

    if (s_wifi_started) {
        mik__rp2_cyw43_clear_reason();
        int err = cyw43_wifi_pm(&cyw43_state, pm);
        if (err != PICO_OK) {
            return mik__result_err_named(ctx, "SetFailed", "Failed to set power save mode: %s",
                                         mik__rp2_cyw43_strerror(err));
        }
    }
    s_power_save = pm;
    return mik__result_ok_void(ctx);
}

static JSValue mik__wifi_get_country(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    if (!s_country_configured) {
        return JS_UNDEFINED;
    }
    return JS_NewStringLen(ctx, s_country, 2);
}

/* ── TX power ──────────────────────────────────────────────────────── */

/* The chip's "qtxpower" variable holds the limit in quarter dBm. */
static JSValue mik__wifi_get_tx_power(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int err = mik__wifi_ensure_started(ctx);
    uint8_t buf[9 + 4] = "qtxpower";
    if (err == PICO_OK) {
        mik__rp2_cyw43_clear_reason();
        err = cyw43_ioctl(&cyw43_state, CYW43_IOCTL_GET_VAR, sizeof(buf), buf, CYW43_ITF_STA);
    }
    if (err != PICO_OK) {
        return mik__result_err_named(ctx, "GetFailed", "Failed to get TX power: %s",
                                     mik__rp2_cyw43_strerror(err));
    }
    uint32_t quarter_dbm;
    memcpy(&quarter_dbm, buf, sizeof(quarter_dbm));
    /* The top bit flags an override. */
    return mik__result_ok(ctx, JS_NewFloat64(ctx, (quarter_dbm & 0xff) * 0.25));
}

static JSValue mik__wifi_set_tx_power(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    double dbm;
    if (JS_ToFloat64(ctx, &dbm, argv[0])) return JS_EXCEPTION;
    /* As on ESP32, before the radio starts; also keeps NaN out of the cast. */
    double quarters = dbm * 4.0;
    if (!(quarters >= 8 && quarters <= 84)) {
        return mik__result_err_named(ctx, "SetFailed", "TX power must be 2 to 21 dBm, got %g",
                                     dbm);
    }
    int err = mik__wifi_ensure_started(ctx);
    if (err == PICO_OK) {
        uint8_t buf[9 + 4] = "qtxpower";
        auto quarter_dbm = static_cast<int32_t>(quarters);
        memcpy(buf + 9, &quarter_dbm, sizeof(quarter_dbm));
        mik__rp2_cyw43_clear_reason();
        err = cyw43_ioctl(&cyw43_state, CYW43_IOCTL_SET_VAR, sizeof(buf), buf, CYW43_ITF_STA);
    }
    if (err != PICO_OK) {
        return mik__result_err_named(ctx, "SetFailed", "Failed to set TX power: %s",
                                     mik__rp2_cyw43_strerror(err));
    }
    return mik__result_ok_void(ctx);
}

/* ── RSSI threshold ───────────────────────────────────────────────── */

/* As on ESP32, one rssi-low event follows each call. */
static JSValue mik__wifi_set_rssi_threshold(JSContext* ctx, JSValue this_val, int argc,
                                             JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__wifi_st(mik_rt));

    int32_t threshold;
    if (JS_ToInt32(ctx, &threshold, argv[0])) return JS_EXCEPTION;

    mik__wifi_st(mik_rt)->rssi_threshold = threshold;
    s_rssi_armed = threshold != 0;
    return mik__result_ok_void(ctx);
}

static JSValue mik__wifi_get_rssi_threshold(JSContext* ctx, JSValue this_val, int argc,
                                             JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    CHECK_NOT_NULL(mik__wifi_st(mik_rt));
    return JS_NewInt32(ctx, mik__wifi_st(mik_rt)->rssi_threshold);
}

/* ── AP deauth station / inactive timeout (not supported) ────────── */

/* The chip's firmware ignores the deauthenticate command. */
static JSValue mik__wifi_ap_deauth_station(JSContext* ctx, JSValue this_val, int argc,
                                            JSValue* argv) {
    return mik__result_err_named(ctx, "SetFailed", "Failed to deauthenticate station: %s",
                                 MIK_WIFI_AP_UNSUPPORTED);
}

static JSValue mik__wifi_ap_get_inactive_timeout(JSContext* ctx, JSValue this_val, int argc,
                                                  JSValue* argv) {
    return mik__result_err_named(ctx, "GetFailed", "Failed to get AP inactive timeout: %s",
                                 MIK_WIFI_AP_UNSUPPORTED);
}

static JSValue mik__wifi_ap_set_inactive_timeout(JSContext* ctx, JSValue this_val, int argc,
                                                  JSValue* argv) {
    return mik__result_err_named(ctx, "SetFailed", "Failed to set AP inactive timeout: %s",
                                 MIK_WIFI_AP_UNSUPPORTED);
}

/* ── Function table ────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik__wifi_proto_funcs[] = {
    MIK_CFUNC_DEF("connect", 2, mik__wifi_connect),
    MIK_CFUNC_DEF("disconnect", 1, mik__wifi_disconnect),
    MIK_CFUNC_DEF("rssi", 0, mik__wifi_rssi),
    MIK_CFUNC_DEF("ip", 0, mik__wifi_ip),
    MIK_CFUNC_DEF("status", 0, mik__wifi_status),
    MIK_CFUNC_DEF("scan", 1, mik__wifi_scan),
    MIK_CFUNC_DEF("on", 2, mik__wifi_on),
    MIK_CFUNC_DEF("off", 2, mik__wifi_off),
    MIK_CFUNC_DEF("mac", 0, mik__wifi_mac),
    MIK_CFUNC_DEF("getHostname", 0, mik__wifi_get_hostname),
    MIK_CFUNC_DEF("getIpConfig", 0, mik__wifi_get_ip_config),
    MIK_CFUNC_DEF("setIpConfig", 1, mik__wifi_set_ip_config),
    MIK_CFUNC_DEF("apStart", 1, mik__wifi_ap_start),
    MIK_CFUNC_DEF("apStop", 0, mik__wifi_ap_stop),
    MIK_CFUNC_DEF("apIsActive", 0, mik__wifi_ap_is_active),
    MIK_CFUNC_DEF("apIp", 0, mik__wifi_ap_ip),
    MIK_CFUNC_DEF("apStations", 0, mik__wifi_ap_stations),
    MIK_CFUNC_DEF("getPowerSave", 0, mik__wifi_get_power_save),
    MIK_CFUNC_DEF("setPowerSave", 1, mik__wifi_set_power_save),
    MIK_CFUNC_DEF("getCountry", 0, mik__wifi_get_country),
    MIK_CFUNC_DEF("getTxPower", 0, mik__wifi_get_tx_power),
    MIK_CFUNC_DEF("setTxPower", 1, mik__wifi_set_tx_power),
    MIK_CFUNC_DEF("getRssiThreshold", 0, mik__wifi_get_rssi_threshold),
    MIK_CFUNC_DEF("setRssiThreshold", 1, mik__wifi_set_rssi_threshold),
    MIK_CFUNC_DEF("apDeauthStation", 1, mik__wifi_ap_deauth_station),
    MIK_CFUNC_DEF("apGetInactiveTimeout", 0, mik__wifi_ap_get_inactive_timeout),
    MIK_CFUNC_DEF("apSetInactiveTimeout", 1, mik__wifi_ap_set_inactive_timeout),
};

/* ── Module init ───────────────────────────────────────────────────── */

static int mik__wifi_module_init(JSContext* ctx, JSModuleDef* m) {
    JSRuntime* rt = JS_GetRuntime(ctx);

    MIK_NewClassID(rt, &mik_wifi_class_id);
    JS_NewClass(rt, mik_wifi_class_id, &mik_wifi_classdef);

    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik__wifi_proto_funcs, countof(mik__wifi_proto_funcs));
    JS_SetClassProto(ctx, mik_wifi_class_id, proto);

    JSValue ctor = JS_NewCFunction2(ctx, mik__wifi_constructor, "Wifi", 0,
                                    JS_CFUNC_constructor, 0);
    JS_SetModuleExport(ctx, m, "Wifi", ctor);
    return 0;
}

static JSModuleDef* mik__wifi_init(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (mik__wifi_slot < 0) mik__wifi_slot = MIK_ReserveModuleSlot();

    auto* state = mik_new<MIKWifiState>(ctx, "wifi state");
    if (!state) return nullptr;
    state->connect_pending = false;
    state->scan_pending = false;
    state->on_connect.reserve(4);
    state->on_disconnect.reserve(4);
    state->on_ap_sta_connect.reserve(4);
    state->on_ap_sta_disconnect.reserve(4);
    state->on_rssi_low.reserve(4);
    mik__wifi_st(mik_rt) = state;

    JSModuleDef* m = JS_NewCModule(ctx, "native:mikro/wifi", mik__wifi_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "Wifi");
    return m;
}

/* ── Event loop consumption ────────────────────────────────────────── */

static const char* mik__disconnect_reason_str(MIKWifiStatus status) {
    switch (status) {
        case MIK_WIFI_NO_SSID_AVAIL:
            return "no-ssid";
        case MIK_WIFI_CONNECT_FAILED:
            return "auth-failed";
        case MIK_WIFI_CONNECTION_LOST:
            return "connection-lost";
        default:
            return "disconnected";
    }
}

static JSValue mik__wifi_new_ip_info(JSContext* ctx, const ip4_addr_t* ip,
                                     const ip4_addr_t* netmask, const ip4_addr_t* gw) {
    char ip_str[16], netmask_str[16], gw_str[16];
    ip4addr_ntoa_r(ip, ip_str, sizeof(ip_str));
    ip4addr_ntoa_r(netmask, netmask_str, sizeof(netmask_str));
    ip4addr_ntoa_r(gw, gw_str, sizeof(gw_str));

    JSValue info = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, info, "ip", JS_NewString(ctx, ip_str));
    JS_SetPropertyStr(ctx, info, "netmask", JS_NewString(ctx, netmask_str));
    JS_SetPropertyStr(ctx, info, "gateway", JS_NewString(ctx, gw_str));
    return info;
}

/* By index: a listener may unsubscribe, and so erase from the vector, while
 * it runs. */
static void mik__wifi_dispatch(JSContext* ctx, std::vector<JSValue>& listeners, JSValue arg) {
    for (size_t i = 0; i < listeners.size(); i++) {
        mik_call_handler(ctx, listeners[i], 1, &arg);
    }
    JS_FreeValue(ctx, arg);
}

static int mik__wifi_compare_rssi(const void* a, const void* b) {
    return static_cast<const MIKWifiScanRecord*>(b)->rssi -
           static_cast<const MIKWifiScanRecord*>(a)->rssi;
}

/* The scan has finished, so the driver task no longer writes the records. */
static void mik__wifi_resolve_scan(JSContext* ctx, MIKWifiState* state) {
    qsort(s_scan_records, s_scan_count, sizeof(MIKWifiScanRecord), mik__wifi_compare_rssi);

    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < s_scan_count; i++) {
        const MIKWifiScanRecord& rec = s_scan_records[i];
        JSValue obj = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, obj, "ssid", mik__new_string_from_ssid(ctx, rec.ssid, rec.ssid_len));

        char bssid_str[18];
        mik__format_mac(bssid_str, sizeof(bssid_str), rec.bssid);
        JS_SetPropertyStr(ctx, obj, "bssid", JS_NewString(ctx, bssid_str));

        JS_SetPropertyStr(ctx, obj, "channel", JS_NewInt32(ctx, rec.channel));
        JS_SetPropertyStr(ctx, obj, "rssi", JS_NewInt32(ctx, rec.rssi));
        JS_SetPropertyStr(ctx, obj, "authMode",
                          JS_NewString(ctx, mik__authmode_str(rec.auth_mode)));
        JS_SetPropertyStr(ctx, obj, "hidden", JS_NewBool(ctx, rec.ssid_len == 0));

        JS_SetPropertyUint32(ctx, arr, i, obj);
    }

    mik__wifi_free_scan_records();

    JSValue result = mik__result_ok(ctx, arr);
    MIK_ResolvePromise(ctx, &state->scan_promise, 1, &result);
    state->scan_pending = false;
}

/* Compare the link with what JS last saw and emit the difference. A failed
 * join never reaches lwIP, so the join state is polled while connecting. */
static void mik__wifi_reconcile(JSContext* ctx, MIKWifiState* state) {
    cyw43_arch_lwip_begin();
    struct netif* n = mik__wifi_netif();
    bool link_up = netif_is_link_up(n);
    ip4_addr_t ip = *netif_ip4_addr(n);
    ip4_addr_t netmask = *netif_ip4_netmask(n);
    ip4_addr_t gw = *netif_ip4_gw(n);
    /* lwIP keeps the address across a link drop, and a DHCP reboot keeps the
     * old lease until the server answers, so only a bound lease counts. */
    bool have_ip = ip.addr != 0 && (s_static_ip || dhcp_supplied_address(n));
    int join = cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
    cyw43_arch_lwip_end();

    if (link_up && !s_link_up) {
        s_link_up = true;
        s_wifi_status = MIK_WIFI_CONNECTED;
    }
    if (link_up && have_ip && ip.addr != s_ip_reported) {
        s_ip_reported = ip.addr;
        s_wifi_status = MIK_WIFI_CONNECTED;
        // Resolve connect promise
        if (state->connect_pending) {
            JSValue result = mik__result_ok(ctx, mik__wifi_new_ip_info(ctx, &ip, &netmask, &gw));
            MIK_ResolvePromise(ctx, &state->connect_promise, 1, &result);
            state->connect_pending = false;
        }
        // Dispatch connect event listeners
        mik__wifi_dispatch(ctx, state->on_connect, mik__wifi_new_ip_info(ctx, &ip, &netmask, &gw));
        return;
    }
    if (!link_up && s_link_up) {
        s_link_up = false;
        s_ip_reported = 0;
        s_wifi_status = MIK_WIFI_CONNECTION_LOST;
        /* ESP32 stays disconnected until the app connects again; stop the
         * chip from rejoining on its own. */
        if (!state->connect_pending) cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
        mik__wifi_dispatch(ctx, state->on_disconnect,
                           JS_NewString(ctx, mik__disconnect_reason_str(s_wifi_status)));
        return;
    }
    if (state->connect_pending && join < 0) {
        /* Leave, or the chip may keep trying and later connect unasked. */
        cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
        s_wifi_status = join == CYW43_LINK_NONET ? MIK_WIFI_NO_SSID_AVAIL : MIK_WIFI_CONNECT_FAILED;
        JSValue result = mik__result_err_named(ctx, "ConnectFailed", "WiFi connection failed: %s",
                                               mik__disconnect_reason_str(s_wifi_status));
        MIK_ResolvePromise(ctx, &state->connect_promise, 1, &result);
        state->connect_pending = false;
        mik__wifi_dispatch(ctx, state->on_disconnect,
                           JS_NewString(ctx, mik__disconnect_reason_str(s_wifi_status)));
    }
}

static void mik__wifi_check_rssi(JSContext* ctx, MIKWifiState* state) {
    int64_t now = MIK_GetPlatform()->get_boot_us();
    if (now < s_rssi_next_poll_us) return;
    s_rssi_next_poll_us = now + MIK_WIFI_RSSI_POLL_US;
    int32_t rssi = 0;
    if (cyw43_wifi_get_rssi(&cyw43_state, &rssi) != PICO_OK || rssi >= state->rssi_threshold) {
        return;
    }
    s_rssi_armed = false;
    mik__wifi_dispatch(ctx, state->on_rssi_low, JS_NewInt32(ctx, rssi));
}

/* Compare the associated stations with the last poll and emit the difference.
 * JS is told only after the list is stored, since a listener may stop the AP. */
static void mik__wifi_poll_ap_stations(JSContext* ctx, MIKWifiState* state) {
    int64_t now = MIK_GetPlatform()->get_boot_us();
    if (now < s_ap_next_poll_us) return;
    s_ap_next_poll_us = now + MIK_WIFI_AP_POLL_US;

    uint8_t macs[sizeof(s_ap_macs)];
    int count = MIK_WIFI_MAX_AP_STATIONS;
    cyw43_wifi_ap_get_stas(&cyw43_state, &count, macs);
    uint8_t left[sizeof(s_ap_macs)], joined[sizeof(s_ap_macs)];
    int left_count = 0, joined_count = 0;
    for (int i = 0; i < s_ap_mac_count; i++) {
        if (!mik__mac_in(s_ap_macs + i * 6, macs, count)) {
            memcpy(left + 6 * left_count++, s_ap_macs + i * 6, 6);
        }
    }
    for (int i = 0; i < count; i++) {
        if (!mik__mac_in(macs + i * 6, s_ap_macs, s_ap_mac_count)) {
            memcpy(joined + 6 * joined_count++, macs + i * 6, 6);
        }
    }
    memcpy(s_ap_macs, macs, count * 6);
    s_ap_mac_count = count;

    for (int i = 0; i < left_count; i++) {
        mik__wifi_dispatch(ctx, state->on_ap_sta_disconnect,
                           mik__wifi_new_station(ctx, left + i * 6));
    }
    for (int i = 0; i < joined_count; i++) {
        mik__wifi_dispatch(ctx, state->on_ap_sta_connect,
                           mik__wifi_new_station(ctx, joined + i * 6));
    }
}

static void mik__wifi_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__wifi_st(mik_rt) || !s_wifi_started) return;

    MIKWifiState* state = mik__wifi_st(mik_rt);

    if (state->scan_pending) {
        cyw43_arch_lwip_begin();
        bool active = cyw43_wifi_scan_active(&cyw43_state);
        cyw43_arch_lwip_end();
        if (!active) {
            /* A scan while connected leaves the connection up. */
            if (s_wifi_status != MIK_WIFI_CONNECTED) s_wifi_status = MIK_WIFI_SCAN_COMPLETED;
            mik__wifi_resolve_scan(ctx, state);
        }
    }
    if (s_net_changed.exchange(false) || state->connect_pending) {
        mik__wifi_reconcile(ctx, state);
    }
    if (s_rssi_armed && s_link_up && !state->on_rssi_low.empty()) {
        mik__wifi_check_rssi(ctx, state);
    }
    if (s_ap_active) mik__wifi_poll_ap_stations(ctx, state);
}

static void mik__wifi_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__wifi_st(mik_rt)) return;

    MIKWifiState* state = mik__wifi_st(mik_rt);

    // Free pending promises
    if (state->connect_pending) {
        MIK_FreePromise(ctx, &state->connect_promise);
    }
    if (state->scan_pending) {
        MIK_FreePromise(ctx, &state->scan_promise);
    }

    // Free event listeners
    for (auto& v : state->on_connect) {
        JS_FreeValue(ctx, v);
    }
    for (auto& v : state->on_disconnect) {
        JS_FreeValue(ctx, v);
    }
    for (auto& v : state->on_ap_sta_connect) {
        JS_FreeValue(ctx, v);
    }
    for (auto& v : state->on_ap_sta_disconnect) {
        JS_FreeValue(ctx, v);
    }
    for (auto& v : state->on_rssi_low) {
        JS_FreeValue(ctx, v);
    }

    delete state;
    mik__wifi_st(mik_rt) = nullptr;
    s_rssi_armed = false;

    /* The next app starts with the radio down and, unless the LED still
     * uses it, the chip powered off. */
    mik__wifi_radio_teardown();
}

MIK_REGISTER_MODULE(wifi, "native:mikro/wifi", mik__wifi_init, mik__wifi_consume, mik__wifi_destroy)
