/* native:mikro/sntp for the Pico 2 W: the contract of the ESP32 module
 * (mik_sntp.cpp in @mikrojs/firmware) on lwIP's SNTP client. lwIP sets the
 * clock from its own task through mik__rp2_sntp_set_time (lwipopts.h), which
 * hands the time to the loop consumer through atomics. */

#include <sys/time.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "lwip/apps/sntp.h"
#include "lwip/tcpip.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "rp2_cyw43.h"

#define MIK_SNTP_MAX_SERVERS 3
static_assert(SNTP_MAX_SERVERS >= MIK_SNTP_MAX_SERVERS);

/* ── SNTP state (attached to MIKRuntime) ───────────────────────────── */

struct MIKSntpState {
    MIKPromise sync_promise;
    bool sync_pending;
    bool running;
    bool background;
};

/* Dynamic module data slot, allocated on first import */
static int mik__sntp_slot = -1;

static inline MIKSntpState*& mik__sntp_st(MIKRuntime* rt) {
    return reinterpret_cast<MIKSntpState*&>(rt->module_data[mik__sntp_slot]);
}

/* The last sync, written by lwIP's task and read by the loop consumer. */
static std::atomic<bool> s_synced{false};
static std::atomic<uint32_t> s_sync_sec{0};
static std::atomic<uint32_t> s_sync_us{0};

/* lwIP keeps the server name pointers, so the names live until stop. */
static char* s_server_names[MIK_SNTP_MAX_SERVERS] = {};

/* ── SNTP sync callback ────────────────────────────────────────────── */

/* Runs in lwIP's task with the core lock held. The Pico SDK keeps the time
 * as an offset from boot, so it is lost on reset. */
extern "C" void mik__rp2_sntp_set_time(uint32_t sec, uint32_t us) {
    struct timeval tv = {.tv_sec = static_cast<time_t>(sec),
                         .tv_usec = static_cast<suseconds_t>(us)};
    settimeofday(&tv, nullptr);
    s_sync_sec.store(sec, std::memory_order_relaxed);
    s_sync_us.store(us, std::memory_order_relaxed);
    s_synced.store(true, std::memory_order_release);
}

/* ── lwIP client ───────────────────────────────────────────────────── */

/* The core lock, not the cyw43 one: that one goes away when WiFi stops,
 * while lwIP stays up. */
static void mik__sntp_client_stop(void) {
    LOCK_TCPIP_CORE();
    sntp_stop();
    for (int i = 0; i < MIK_SNTP_MAX_SERVERS; i++) {
        sntp_setservername(i, nullptr);
    }
    UNLOCK_TCPIP_CORE();
    for (int i = 0; i < MIK_SNTP_MAX_SERVERS; i++) {
        free(s_server_names[i]);
        s_server_names[i] = nullptr;
    }
    s_synced.store(false, std::memory_order_relaxed);
}

static const char* mik__sntp_client_start(const char* const* servers, int count) {
    if (!mik__rp2_cyw43_lwip_up()) return "WiFi is not started";
    for (int i = 0; i < count; i++) {
        s_server_names[i] = strdup(servers[i]);
        if (!s_server_names[i]) {
            mik__sntp_client_stop();
            return "out of memory";
        }
    }
    LOCK_TCPIP_CORE();
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    for (int i = 0; i < count; i++) {
        sntp_setservername(i, s_server_names[i]);
    }
    sntp_init();
    UNLOCK_TCPIP_CORE();
    return nullptr;
}

/* ── JS functions ──────────────────────────────────────────────────── */

static JSValue mik__sntp_sync(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    MIKSntpState* state = mik__sntp_st(mik_rt);
    CHECK_NOT_NULL(state);

    /* arg 0: servers (array of strings) */
    /* arg 1: timezone (string) */
    /* arg 2: background (bool) */

    if (!JS_IsArray(argv[0])) {
        return JS_ThrowTypeError(ctx, "expected servers to be an array");
    }

    /* Extract server strings */
    JSValue len_val = JS_GetPropertyStr(ctx, argv[0], "length");
    int32_t server_count = 0;
    JS_ToInt32(ctx, &server_count, len_val);
    JS_FreeValue(ctx, len_val);

    if (server_count <= 0 || server_count > MIK_SNTP_MAX_SERVERS) {
        return JS_ThrowRangeError(ctx, "expected 1-%d servers, got %d", MIK_SNTP_MAX_SERVERS,
                                  server_count);
    }

    const char* servers[MIK_SNTP_MAX_SERVERS] = {};
    for (int32_t i = 0; i < server_count; i++) {
        JSValue elem = JS_GetPropertyUint32(ctx, argv[0], i);
        servers[i] = JS_ToCString(ctx, elem);
        JS_FreeValue(ctx, elem);
        if (!servers[i]) {
            for (int32_t j = 0; j < i; j++) JS_FreeCString(ctx, servers[j]);
            return JS_EXCEPTION;
        }
    }

    /* Set timezone */
    const char* tz = JS_ToCString(ctx, argv[1]);
    if (!tz) {
        for (int32_t i = 0; i < server_count; i++) JS_FreeCString(ctx, servers[i]);
        return JS_EXCEPTION;
    }
    setenv("TZ", tz, 1);
    tzset();
    JS_FreeCString(ctx, tz);

    bool background = JS_ToBool(ctx, argv[2]);

    /* If already running, tear down first */
    if (state->running) {
        if (state->sync_pending) {
            JSValue cancel_err = mik__result_err_tag(ctx, "Cancelled");
            MIK_ResolvePromise(ctx, &state->sync_promise, 1, &cancel_err);
            state->sync_pending = false;
        }
        mik__sntp_client_stop();
        state->running = false;
    }

    const char* err = mik__sntp_client_start(servers, server_count);
    for (int32_t i = 0; i < server_count; i++) JS_FreeCString(ctx, servers[i]);
    if (err) {
        return mik__result_err_named(ctx, "InitFailed", "SNTP init failed: %s", err);
    }

    state->running = true;
    state->background = background;

    /* Create and return promise wrapped in result */
    JSValue promise = MIK_InitPromise(ctx, &state->sync_promise);
    if (JS_IsException(promise)) {
        /* OOM building the promise. Tear down so we don't leave a half-started
         * sync, and crucially do NOT set sync_pending: MIK_InitPromise leaves
         * sync_promise.rfuncs unwritten on failure, so a later consume/destroy
         * would free dangling values (gc_decref refcount underflow). */
        mik__sntp_client_stop();
        state->running = false;
        return JS_EXCEPTION;
    }
    state->sync_pending = true;

    return mik__result_ok(ctx, promise);
}

static JSValue mik__sntp_stop(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    MIKSntpState* state = mik__sntp_st(mik_rt);
    CHECK_NOT_NULL(state);

    if (state->running) {
        mik__sntp_client_stop();
        state->running = false;
    }

    return JS_UNDEFINED;
}

static JSValue mik__sntp_set_timezone(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    const char* tz = JS_ToCString(ctx, argv[0]);
    if (!tz) return JS_EXCEPTION;
    setenv("TZ", tz, 1);
    tzset();
    JS_FreeCString(ctx, tz);
    return JS_UNDEFINED;
}

/* ── Module init ───────────────────────────────────────────────────── */

static int mik__sntp_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "sync", JS_NewCFunction(ctx, mik__sntp_sync, "sync", 3));
    JS_SetModuleExport(ctx, m, "stop", JS_NewCFunction(ctx, mik__sntp_stop, "stop", 0));
    JS_SetModuleExport(ctx, m, "setTimezone",
                       JS_NewCFunction(ctx, mik__sntp_set_timezone, "setTimezone", 1));
    return 0;
}

/* ── Public API ────────────────────────────────────────────────────── */

static JSModuleDef* mik__sntp_init(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (mik__sntp_slot < 0) mik__sntp_slot = MIK_ReserveModuleSlot();

    auto* state = mik_new<MIKSntpState>(ctx, "sntp state");
    if (!state) return nullptr;
    state->sync_pending = false;
    state->running = false;
    state->background = false;

    mik__sntp_st(mik_rt) = state;

    JSModuleDef* m = JS_NewCModule(ctx, "native:mikro/sntp", mik__sntp_module_init);
    if (!m) {
        /* The loop consumer (mik__sntp_destroy) is only registered when init
         * returns a non-null module (see modules.cpp). Clean up manually. */
        delete state;
        mik__sntp_st(mik_rt) = nullptr;
        return nullptr;
    }
    JS_AddModuleExport(ctx, m, "sync");
    JS_AddModuleExport(ctx, m, "stop");
    JS_AddModuleExport(ctx, m, "setTimezone");
    return m;
}

static void mik__sntp_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__sntp_st(mik_rt)) return;

    MIKSntpState* state = mik__sntp_st(mik_rt);

    if (!s_synced.exchange(false, std::memory_order_acquire)) return;
    if (state->sync_pending) {
        /* Build result object: { time: <milliseconds since epoch> } */
        double time_ms = static_cast<double>(s_sync_sec.load(std::memory_order_relaxed)) * 1000.0 +
                         static_cast<double>(s_sync_us.load(std::memory_order_relaxed)) / 1000.0;
        JSValue time_obj = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, time_obj, "time", JS_NewFloat64(ctx, time_ms));
        JSValue result = mik__result_ok(ctx, time_obj);

        MIK_ResolvePromise(ctx, &state->sync_promise, 1, &result);
        state->sync_pending = false;

        /* If not background mode, stop SNTP after first sync */
        if (!state->background) {
            mik__sntp_client_stop();
            state->running = false;
        }
    }
}

static void mik__sntp_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (!mik__sntp_st(mik_rt)) return;

    MIKSntpState* state = mik__sntp_st(mik_rt);

    if (state->running) {
        mik__sntp_client_stop();
        state->running = false;
    }

    if (state->sync_pending) {
        MIK_FreePromise(ctx, &state->sync_promise);
        state->sync_pending = false;
    }

    s_synced.store(false, std::memory_order_relaxed);
    delete state;
    mik__sntp_st(mik_rt) = nullptr;
}

MIK_REGISTER_MODULE(sntp, "native:mikro/sntp", mik__sntp_init, mik__sntp_consume, mik__sntp_destroy)
