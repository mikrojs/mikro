/* MIKDeviceStore for the RP2: the app on the LittleFS at /appfs, env vars and
 * kv seeds in the file-backed key store. Mirrors the ESP32's NVS namespaces:
 * mik.env holds values, mik.sec marks the secret ones. */

#include "rp2_device_store.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include "boot/rp2_boot.h"
#include "hardware/regs/addressmap.h"
#include "mikrojs/ota.h"
#include "mikrojs/platform.h"
#include "rp2_fs.h"
#include "rp2_kv.h"

static constexpr const char* kEnvNs = "mik.env";
static constexpr const char* kSecretNs = "mik.sec";
/* Same cap as the ESP32 store; the config handler refuses longer values. */
static constexpr size_t kEnvValueMax = 512;

extern "C" char __flash_binary_start;
extern "C" char __flash_binary_end;

/* FNV-1a over the firmware image, so a reflash invalidates the deploy diff
 * the way the ELF hash does on ESP32. Read from flash once, on first use. */
static const char* rp2_firmware_hash(void) {
    static char hex[17];
    if (hex[0] == '\0') {
        uint64_t hash = 0xcbf29ce484222325ull;
        for (const char* p = &__flash_binary_start; p < &__flash_binary_end; p++) {
            hash = (hash ^ static_cast<uint8_t>(*p)) * 0x100000001b3ull;
        }
        snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
    }
    return hex;
}

static bool is_secret(const char* key) {
    return mik__rp2_kv_get(kSecretNs, key, nullptr, 0) >= 0;
}

struct EnvEachCtx {
    MIKEnvEachFn fn;
    void* ud;
};

/* Reads an env var's value into `value` (kEnvValueMax bytes). */
static bool env_read(const char* key, char* value) {
    int len = mik__rp2_kv_get(kEnvNs, key, reinterpret_cast<uint8_t*>(value), kEnvValueMax - 1);
    if (len < 0 || static_cast<size_t>(len) >= kEnvValueMax) return false;
    value[len] = '\0';
    return true;
}

static void env_each_key(const char* key, void* ud) {
    auto* ctx = static_cast<EnvEachCtx*>(ud);
    /* A secret's value is not read: it never leaves the device. */
    bool secret = is_secret(key);
    char value[kEnvValueMax];
    bool have = !secret && env_read(key, value);
    ctx->fn(key, have ? value : nullptr, secret, ctx->ud);
}

static void rp2_env_each(MIKEnvEachFn fn, void* ud) {
    EnvEachCtx ctx = {fn, ud};
    mik__rp2_kv_each(kEnvNs, env_each_key, &ctx);
}

static void env_load_key(const char* key, void* ud) {
    char value[kEnvValueMax];
    if (env_read(key, value)) MIK_SetEnvVar(static_cast<MIKRuntime*>(ud), key, value);
}

void mik__rp2_load_env(MIKRuntime* mik_rt) {
    mik__rp2_kv_each(kEnvNs, env_load_key, mik_rt);
}

void mik__rp2_apply_log_level(void) {
    mik__rp2_set_log_level(MIK_LOG_WARN);
    char value[kEnvValueMax];
    if (!env_read("MIK_LOG_LEVEL", value)) return;
    static const struct {
        const char* name;
        int level;
    } kLevels[] = {{"error", MIK_LOG_ERROR}, {"warn", MIK_LOG_WARN},       {"warning", MIK_LOG_WARN},
                   {"info", MIK_LOG_INFO},   {"debug", MIK_LOG_DEBUG},     {"verbose", MIK_LOG_VERBOSE},
                   {"trace", MIK_LOG_VERBOSE}};
    for (const auto& l : kLevels) {
        if (strcasecmp(value, l.name) == 0) mik__rp2_set_log_level(l.level);
    }
}

static bool rp2_env_set(const char* key, const char* value, bool secret, bool* out_changed) {
    size_t len = strlen(value);
    char old[kEnvValueMax];
    int old_len = mik__rp2_kv_get(kEnvNs, key, reinterpret_cast<uint8_t*>(old), sizeof(old));
    bool same = old_len >= 0 && static_cast<size_t>(old_len) == len &&
                memcmp(old, value, len) == 0 && is_secret(key) == secret;
    if (out_changed) *out_changed = !same;
    if (same) return true;

    /* The flag goes first and comes off last, so a failed or cut-off write
     * never leaves a secret readable as plain text (as on ESP32). */
    const uint8_t flag = 1;
    if (secret && !mik__rp2_kv_set(kSecretNs, key, &flag, 1)) return false;
    if (!mik__rp2_kv_set(kEnvNs, key, reinterpret_cast<const uint8_t*>(value), len)) {
        return false;
    }
    return secret || mik__rp2_kv_delete(kSecretNs, key) >= 0;
}

static bool rp2_env_delete(const char* key) {
    bool existed = mik__rp2_kv_delete(kEnvNs, key) == 1;
    mik__rp2_kv_delete(kSecretNs, key);
    return existed;
}

static bool rp2_env_get(const char* key, char* out, size_t cap) {
    return cap >= kEnvValueMax && env_read(key, out);
}

static MIKOtaKvStatus rp2_kv_get(const char* ns, const char* key, uint8_t* out,
                                 size_t* inout_len) {
    int len = mik__rp2_kv_get(ns, key, out, out ? *inout_len : 0);
    if (len < 0) return errno == ENOENT ? MIK_OTA_KV_ABSENT : MIK_OTA_KV_ERROR;
    if (len == 0) return MIK_OTA_KV_ABSENT;
    if (out && static_cast<size_t>(len) > *inout_len) return MIK_OTA_KV_ERROR;
    *inout_len = static_cast<size_t>(len);
    return MIK_OTA_KV_OK;
}

/* OTA install state: one file per key in mik.ota, written as it is set, so
 * open, close and commit have nothing to do. u8 is one byte, u32 four bytes
 * little-endian, a string its bytes without the NUL. */
static constexpr const char* kOtaNs = "mik.ota";

static void* rp2_state_open(bool writable) {
    static int handle;
    return &handle;
}

static void rp2_state_close(void* h) {}
static bool rp2_state_commit(void* h) { return true; }

static bool rp2_state_get_u8(void* h, const char* key, uint8_t* out) {
    uint8_t v;
    if (mik__rp2_kv_get(kOtaNs, key, &v, 1) != 1) return false;
    *out = v;
    return true;
}

static bool rp2_state_set_u8(void* h, const char* key, uint8_t value) {
    return mik__rp2_kv_set(kOtaNs, key, &value, 1);
}

static bool rp2_state_get_u32(void* h, const char* key, uint32_t* out) {
    uint8_t b[4];
    if (mik__rp2_kv_get(kOtaNs, key, b, sizeof(b)) != 4) return false;
    *out = b[0] | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
    return true;
}

static bool rp2_state_set_u32(void* h, const char* key, uint32_t value) {
    const uint8_t b[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
                          static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
    return mik__rp2_kv_set(kOtaNs, key, b, sizeof(b));
}

static bool rp2_state_get_str(void* h, const char* key, char* out, size_t cap) {
    int len = mik__rp2_kv_get(kOtaNs, key, reinterpret_cast<uint8_t*>(out), cap - 1);
    if (len <= 0 || static_cast<size_t>(len) >= cap) {
        out[0] = '\0';
        return false;
    }
    out[len] = '\0';
    return true;
}

static bool rp2_state_set_str(void* h, const char* key, const char* value) {
    return mik__rp2_kv_set(kOtaNs, key, reinterpret_cast<const uint8_t*>(value), strlen(value));
}

static void rp2_state_erase(void* h, const char* key) { mik__rp2_kv_delete(kOtaNs, key); }

const MIKDeviceStore mik__rp2_device_store = {
    .fs_base = MIK_RP2_FS_MOUNT,
    .firmware_hash = rp2_firmware_hash,
    .stage_build = MIK_OtaStageAdopt,
    .env_each = rp2_env_each,
    .env_set = rp2_env_set,
    .env_delete = rp2_env_delete,
    .env_get = rp2_env_get,
    .kv_set = mik__rp2_kv_set,
    .kv_delete = mik__rp2_kv_delete,
    .kv_get = rp2_kv_get,
    .state_open = rp2_state_open,
    .state_close = rp2_state_close,
    .state_commit = rp2_state_commit,
    .state_get_u8 = rp2_state_get_u8,
    .state_set_u8 = rp2_state_set_u8,
    .state_get_u32 = rp2_state_get_u32,
    .state_set_u32 = rp2_state_set_u32,
    .state_get_str = rp2_state_get_str,
    .state_set_str = rp2_state_set_str,
    .state_erase = rp2_state_erase,
};
