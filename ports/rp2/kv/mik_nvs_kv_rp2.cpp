/**
 * native:mikro/nvs_kv for RP2: the contract of the ESP32 module (mik_nvs_kv.cpp in
 * @mikrojs/firmware) on top of the file store. Values are CBOR blobs; app data
 * lives in "mik.kv", runtime state in "mik.sys". The ESP32 limits are kept so
 * apps behave the same on both targets.
 */

#include <cerrno>
#include <cstring>

#include <nanocbor/nanocbor.h>

#include "mikrojs/cbor_helpers.h"
#include "mikrojs/errors.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "rp2_kv.h"

#define MIK_NVS_KV_NS "mik.kv"
#define MIK_NVS_SYS_NS "mik.sys"
#define MIK_NVS_MAX_KEY_LEN 15
#define MIK_NVS_MAX_VAL_LEN (16 * 1024)
/* info() counts space in slots the size of an NVS entry, as ESP32 does. */
#define MIK_NVS_ENTRY_BYTES 32

/* magic selects the namespace: 0 = mik.kv (app data), 1 = mik.sys (runtime) */
static const char* mik__nvs_ns(int magic) {
    return magic ? MIK_NVS_SYS_NS : MIK_NVS_KV_NS;
}

static JSValue mik__nvs_kv_set(JSContext* ctx, JSValue this_val, int argc, JSValue* argv,
                               int magic) {
    const char* key = JS_ToCString(ctx, argv[0]);
    if (!key) return JS_EXCEPTION;
    size_t key_len = strlen(key);

    if (key_len == 0 || key_len > MIK_NVS_MAX_KEY_LEN) {
        JS_FreeCString(ctx, key);
        return mik__result_err(ctx, MIK_ERR_KV_INVALID_KEY, 0,
                               "NVS key length must be 1-%d bytes", MIK_NVS_MAX_KEY_LEN);
    }

    /* CBOR-encode the value (two-pass: measure then encode) */
    nanocbor_encoder_t enc;
    nanocbor_encoder_init(&enc, nullptr, 0);
    if (mik__cbor_encode_value(ctx, &enc, argv[1], 0) < 0) {
        JS_FreeCString(ctx, key);
        return mik__result_err(ctx, MIK_ERR_KV_ENCODE, 0, "NVS value is not CBOR-encodable");
    }
    size_t val_len = nanocbor_encoded_len(&enc);

    if (val_len > MIK_NVS_MAX_VAL_LEN) {
        JS_FreeCString(ctx, key);
        return mik__result_err(ctx, MIK_ERR_KV_TOO_LARGE, 0,
                               "NVS value exceeds %d bytes", MIK_NVS_MAX_VAL_LEN);
    }

    auto* buf = static_cast<uint8_t*>(js_malloc(ctx, val_len > 0 ? val_len : 1));
    if (!buf) {
        JS_FreeCString(ctx, key);
        return JS_EXCEPTION;
    }
    /* Getters run again here and may return something else: check the size matches. */
    nanocbor_encoder_init(&enc, buf, val_len);
    if (mik__cbor_encode_value(ctx, &enc, argv[1], 0) < 0 ||
        nanocbor_encoded_len(&enc) != val_len) {
        js_free(ctx, buf);
        JS_FreeCString(ctx, key);
        return mik__result_err(ctx, MIK_ERR_KV_ENCODE, 0,
                               "NVS value changed while it was encoded");
    }

    bool ok = mik__rp2_kv_set(mik__nvs_ns(magic), key, buf, val_len);
    int err = errno;
    js_free(ctx, buf);
    JS_FreeCString(ctx, key);

    if (ok) {
        return mik__result_ok_void(ctx);
    }
    /* EINVAL: the store takes no leading '.' and no '/' in a key. */
    if (err == EINVAL) {
        return mik__result_err(ctx, MIK_ERR_KV_INVALID_KEY, err,
                               "NVS key must not start with '.' or contain '/'");
    }
    return mik__result_err(ctx, err == ENOSPC ? MIK_ERR_KV_STORAGE_FULL : MIK_ERR_KV_WRITE, err,
                           "NVS set failed: %s", strerror(err));
}

static JSValue mik__nvs_kv_get(JSContext* ctx, JSValue this_val, int argc, JSValue* argv,
                               int magic) {
    const char* key = JS_ToCString(ctx, argv[0]);
    if (!key) return JS_EXCEPTION;
    size_t key_len = strlen(key);

    if (key_len == 0 || key_len > MIK_NVS_MAX_KEY_LEN) {
        JS_FreeCString(ctx, key);
        return JS_UNDEFINED;
    }

    /* Absence is the only silent outcome (EINVAL: a key set() never accepts).
     * Every other failure throws, so a failed read is never mistaken for
     * "not stored". */
    const char* ns = mik__nvs_ns(magic);
    int len = mik__rp2_kv_get(ns, key, nullptr, 0);
    if (len == 0 || (len < 0 && (errno == ENOENT || errno == EINVAL))) {
        JS_FreeCString(ctx, key);
        return JS_UNDEFINED;
    }
    if (len < 0) {
        JS_ThrowPlainError(ctx, "nvs read failed for \"%s\": %s", key, strerror(errno));
        JS_FreeCString(ctx, key);
        return JS_EXCEPTION;
    }

    auto* buf = static_cast<uint8_t*>(js_malloc(ctx, len));
    if (!buf) {
        JS_FreeCString(ctx, key);
        return JS_EXCEPTION;
    }
    if (mik__rp2_kv_get(ns, key, buf, len) != len) {
        JS_ThrowPlainError(ctx, "nvs read failed for \"%s\": %s", key, strerror(errno));
        JS_FreeCString(ctx, key);
        js_free(ctx, buf);
        return JS_EXCEPTION;
    }
    JS_FreeCString(ctx, key);

    nanocbor_value_t decoder;
    nanocbor_decoder_init(&decoder, buf, len);
    JSValue result = mik__cbor_decode_value(ctx, &decoder, 0);
    js_free(ctx, buf);

    /* A stored blob that does not decode is corruption, not absence. The
     * decoder signals malformed input by value with no pending exception.
     * TypeError marks it: the kv layer deletes and heals on TypeError only. */
    if (JS_IsException(result) && !JS_HasException(ctx)) {
        return JS_ThrowTypeError(ctx, "stored nvs value is not valid CBOR");
    }
    return result;
}

static JSValue mik__nvs_kv_remove(JSContext* ctx, JSValue this_val, int argc, JSValue* argv,
                                  int magic) {
    const char* key = JS_ToCString(ctx, argv[0]);
    if (!key) return JS_EXCEPTION;
    int removed = mik__rp2_kv_delete(mik__nvs_ns(magic), key);
    JS_FreeCString(ctx, key);
    /* A key that was not there is gone all the same. */
    return JS_NewBool(ctx, removed >= 0);
}

static JSValue mik__nvs_kv_clear(JSContext* ctx, JSValue this_val, int argc, JSValue* argv,
                                 int magic) {
    if (!mik__rp2_kv_clear(mik__nvs_ns(magic))) {
        int err = errno;
        return mik__result_err(ctx, MIK_ERR_KV_WRITE, err, "NVS clear failed: %s", strerror(err));
    }
    return mik__result_ok_void(ctx);
}

static void mik__nvs_kv_count(const char* key, void* ud) {
    (*static_cast<int32_t*>(ud))++;
}

static JSValue mik__nvs_kv_info(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t entries = 0;
    mik__rp2_kv_each(MIK_NVS_KV_NS, mik__nvs_kv_count, &entries);

    size_t total = 0;
    size_t used = 0;
    (void)mik__rp2_kv_usage(&total, &used); /* zeros when not mounted, as on ESP32 */
    total /= MIK_NVS_ENTRY_BYTES;
    used /= MIK_NVS_ENTRY_BYTES;
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "entries", JS_NewInt32(ctx, entries));
    JS_SetPropertyStr(ctx, obj, "used", JS_NewInt32(ctx, static_cast<int32_t>(used)));
    JS_SetPropertyStr(ctx, obj, "total", JS_NewInt32(ctx, static_cast<int32_t>(total)));
    JS_SetPropertyStr(ctx, obj, "free", JS_NewInt32(ctx, static_cast<int32_t>(total - used)));
    return obj;
}

/* ── Module init ─────────────────────────────────────────────────── */

static int mik__nvs_kv_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "set",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_set, "set", 2,
                                            JS_CFUNC_generic_magic, 0));
    JS_SetModuleExport(ctx, m, "get",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_get, "get", 1,
                                            JS_CFUNC_generic_magic, 0));
    JS_SetModuleExport(ctx, m, "remove",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_remove, "remove", 1,
                                            JS_CFUNC_generic_magic, 0));
    JS_SetModuleExport(ctx, m, "clear",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_clear, "clear", 0,
                                            JS_CFUNC_generic_magic, 0));
    JS_SetModuleExport(ctx, m, "sysSet",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_set, "sysSet", 2,
                                            JS_CFUNC_generic_magic, 1));
    JS_SetModuleExport(ctx, m, "sysGet",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_get, "sysGet", 1,
                                            JS_CFUNC_generic_magic, 1));
    JS_SetModuleExport(ctx, m, "sysRemove",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_remove, "sysRemove", 1,
                                            JS_CFUNC_generic_magic, 1));
    JS_SetModuleExport(ctx, m, "sysClear",
                       JS_NewCFunctionMagic(ctx, mik__nvs_kv_clear, "sysClear", 0,
                                            JS_CFUNC_generic_magic, 1));
    JS_SetModuleExport(ctx, m, "info", JS_NewCFunction(ctx, mik__nvs_kv_info, "info", 0));
    return 0;
}

static JSModuleDef* mik__nvs_kv_init(JSContext* ctx) {
    JSModuleDef* m = JS_NewCModule(ctx, "native:mikro/nvs_kv", mik__nvs_kv_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "set");
    JS_AddModuleExport(ctx, m, "get");
    JS_AddModuleExport(ctx, m, "remove");
    JS_AddModuleExport(ctx, m, "clear");
    JS_AddModuleExport(ctx, m, "sysSet");
    JS_AddModuleExport(ctx, m, "sysGet");
    JS_AddModuleExport(ctx, m, "sysRemove");
    JS_AddModuleExport(ctx, m, "sysClear");
    JS_AddModuleExport(ctx, m, "info");
    return m;
}

MIK_REGISTER_MODULE(nvs_kv, "native:mikro/nvs_kv", mik__nvs_kv_init, nullptr, nullptr)
