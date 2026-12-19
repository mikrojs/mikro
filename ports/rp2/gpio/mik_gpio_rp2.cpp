/**
 * mikro/gpio for RP2: the contract of the ESP32 module (mik_gpio.cpp in
 * @mikrojs/firmware) on the Pico SDK. Each factory validates, claims the GPIO
 * pin, configures it and returns Result<handle>. DigitalIn.onChange enables an
 * any-edge interrupt that only sets a flag; the loop consumer reads the pad
 * and emits real level changes.
 */

#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

#include "hardware/adc.h"
#include "hardware/gpio.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "rp2_gpio.h"

#ifdef CYW43_WL_GPIO_LED_PIN
#include "cyw43/rp2_cyw43.h"
#include "pico/cyw43_arch.h"
/* The Pico 2 W's LED is on the radio's WL_GPIO0, not on a chip pin. DigitalOut
 * takes it as GPIO 64 (WL_GPIOn is 64 + n); the first use powers the radio up. */
static constexpr int kLedGpio = 64 + CYW43_WL_GPIO_LED_PIN;
#endif

enum MIKGpioKind : uint8_t { MIK_GPIO_OUT, MIK_GPIO_IN, MIK_GPIO_ADC };

struct MIKGpioState {
    int gpio;
    MIKGpioKind kind;
    bool released;
    bool warned_after_end; /* use after end() is reported once per handle */
    /* DigitalIn events. `self` is a borrowed pointer back to the handle, which
     * owns this state; MIK_KeepHandle keeps the handle alive until end(). */
    JSContext* ctx;
    JSValue self;
    JSValue observable;
    JSValue next_fn;
    JSValue complete_fn;
    int last_emitted;
    bool irq_on;
    MIKGpioState* next_live;
};

static JSClassID mik_digital_out_class_id;
static JSClassID mik_digital_in_class_id;
static JSClassID mik_analog_in_class_id;

/* DigitalIn handles with onChange live, across runtimes (entries carry ctx). */
static MIKGpioState* s_live_head = nullptr;

/* Set by the interrupt, cleared by the loop consumer. A claimed GPIO pin has
 * one handle, so the GPIO number identifies it. */
static std::atomic<bool> s_pending[NUM_BANK0_GPIOS];

static const char* const s_owner_names[] = {"DigitalOut", "DigitalIn", "AnalogIn"};

static const uint32_t MIK__GPIO_EDGES = GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL;

/* ── Helpers ─────────────────────────────────────────────────────── */

static MIKGpioState* mik__gpio_get(JSContext* ctx, JSValueConst this_val, JSClassID class_id) {
    return static_cast<MIKGpioState*>(JS_GetOpaque2(ctx, this_val, class_id));
}

/* Returns the InvalidGpio Result unless `gpio` exists, else JS_UNDEFINED. */
static JSValue mik__gpio_check(JSContext* ctx, int gpio) {
    if (gpio >= 0 && gpio < static_cast<int>(NUM_BANK0_GPIOS)) return JS_UNDEFINED;
#ifdef CYW43_WL_GPIO_LED_PIN
    if (gpio == kLedGpio) {
        return mik__result_err_named(ctx, "InvalidGpio",
                                     "GPIO %d is the onboard LED, which only DigitalOut drives",
                                     gpio);
    }
#endif
    return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s", gpio,
                                 MIK_GetPlatform()->get_chip_name());
}

/* Claims `gpio` for the handle kind, or returns the GpioInUse Result. */
static JSValue mik__gpio_claim(JSContext* ctx, int gpio, MIKGpioKind kind) {
    return MIK_ClaimGpios(ctx, &gpio, 1, s_owner_names[kind]);
}

/* Converts a JS value to a pin level. Returns false unless it is the number 0 or 1. */
static bool mik__gpio_to_level(JSContext* ctx, JSValueConst v, int* out) {
    double d;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || (d != 0 && d != 1)) return false;
    *out = static_cast<int>(d);
    return true;
}

/* Reads options.<name> as a pin level. Returns -1 with a TypeError pending. */
static int mik__gpio_level_option(JSContext* ctx, JSValueConst options, const char* name,
                                  int* out) {
    if (JS_IsUndefined(options)) return 0;
    JSValue v = JS_GetPropertyStr(ctx, options, name);
    if (JS_IsException(v)) return -1;
    int rc = 0;
    if (!JS_IsUndefined(v) && !mik__gpio_to_level(ctx, v, out)) {
        JS_ThrowTypeError(ctx, "%s must be 0 or 1", name);
        rc = -1;
    }
    JS_FreeValue(ctx, v);
    return rc;
}

/* Reads options.<name> as one of `choices`, writing its index. Returns -1 with
 * a TypeError pending. */
static int mik__gpio_enum_option(JSContext* ctx, JSValueConst options, const char* name,
                                const char* const* choices, int count, const char* expected,
                                int* out) {
    if (JS_IsUndefined(options)) return 0;
    JSValue v = JS_GetPropertyStr(ctx, options, name);
    if (JS_IsException(v)) return -1;
    if (JS_IsUndefined(v)) return 0;
    const char* s = JS_IsString(v) ? JS_ToCString(ctx, v) : nullptr;
    JS_FreeValue(ctx, v);
    int found = -1;
    for (int i = 0; s && i < count; i++) {
        if (strcmp(s, choices[i]) == 0) found = i;
    }
    JS_FreeCString(ctx, s);
    if (found < 0) {
        JS_ThrowTypeError(ctx, "%s must be %s", name, expected);
        return -1;
    }
    *out = found;
    return 0;
}

/* Validates the (gpio, options) arguments shared by the factories. */
static int mik__gpio_args(JSContext* ctx, int argc, JSValueConst* argv, int* gpio) {
    double d = 0;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &d, argv[0]) ||
        std::trunc(d) != d || std::fabs(d) > INT32_MAX) {
        /* Reject NaN and fractions instead of truncating them to a real pin. */
        JS_ThrowTypeError(ctx, "gpio must be an integer");
        return -1;
    }
    *gpio = static_cast<int>(d);
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsObject(argv[1])) {
        JS_ThrowTypeError(ctx, "options must be an object");
        return -1;
    }
    return 0;
}

/* Gives the pad back as it was at reset (not driven, pull-down on) and drops
 * the claim. ESP32 leaves the pad configured because the chip resets between
 * app runs; this port restarts the app in place, so a driven pin would outlive
 * its app. */
static void mik__gpio_release(int gpio, MIKGpioKind kind) {
#ifdef CYW43_WL_GPIO_LED_PIN
    if (gpio == kLedGpio) {
        (void)cyw43_gpio_set(&cyw43_state, CYW43_WL_GPIO_LED_PIN, false);
        mik__rp2_cyw43_release(MIK_RP2_CYW43_LED);
        MIK_ReleaseGpio(gpio, s_owner_names[kind]);
        return;
    }
#endif
    gpio_deinit(gpio);
    gpio_set_pulls(gpio, false, true);
    MIK_ReleaseGpio(gpio, s_owner_names[kind]);
}

/* Wraps a claimed, configured GPIO pin in a handle and returns Result.ok(handle).
 * On failure the pin is released. */
static JSValue mik__gpio_new_handle(JSContext* ctx, JSClassID class_id, int gpio,
                                    MIKGpioKind kind) {
    auto* s = mik_new<MIKGpioState>(ctx, "gpio state");
    if (!s) {
        mik__gpio_release(gpio, kind);
        return JS_EXCEPTION;
    }
    JSValue obj = JS_NewObjectClass(ctx, class_id);
    if (JS_IsException(obj)) {
        mik__gpio_release(gpio, kind);
        delete s;
        return obj;
    }
    s->gpio = gpio;
    s->kind = kind;
    s->self = JS_UNDEFINED;
    s->observable = JS_UNDEFINED;
    s->next_fn = JS_UNDEFINED;
    s->complete_fn = JS_UNDEFINED;
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

static void mik__gpio_unlink_live(MIKGpioState* s) {
    for (MIKGpioState** p = &s_live_head; *p; p = &(*p)->next_live) {
        if (*p == s) {
            *p = s->next_live;
            s->next_live = nullptr;
            return;
        }
    }
}

/* Reports use of a handle after end() once, so a loop that keeps using it
 * does not flood the console. */
static void mik__gpio_warn_after_end(MIKGpioState* s, const char* call) {
    if (!s->released || s->warned_after_end) return;
    s->warned_after_end = true;
    mik__print_error_line("GPIO %d: %s after end(); the handle no longer owns the pin", s->gpio,
                          call);
}

static void mik__gpio_irq_off(MIKGpioState* s) {
    if (!s->irq_on) return;
    gpio_set_irq_enabled(s->gpio, MIK__GPIO_EDGES, false);
    s->irq_on = false;
}

/* ── Finalizers ──────────────────────────────────────────────────── */

static void mik__gpio_finalizer_common(JSRuntime* rt, MIKGpioState* s) {
    if (!s) return;
    /* A kept handle only reaches here after end() or after mik__gpio_destroy,
     * both of which unlink it. */
    mik__gpio_irq_off(s);
    if (!s->released) mik__gpio_release(s->gpio, s->kind);
    JS_FreeValueRT(rt, s->observable);
    JS_FreeValueRT(rt, s->next_fn);
    JS_FreeValueRT(rt, s->complete_fn);
    delete s;
}

static void mik__digital_out_finalizer(JSRuntime* rt, JSValue val) {
    mik__gpio_finalizer_common(
        rt, static_cast<MIKGpioState*>(JS_GetOpaque(val, mik_digital_out_class_id)));
}

static void mik__digital_in_finalizer(JSRuntime* rt, JSValue val) {
    mik__gpio_finalizer_common(
        rt, static_cast<MIKGpioState*>(JS_GetOpaque(val, mik_digital_in_class_id)));
}

static void mik__analog_in_finalizer(JSRuntime* rt, JSValue val) {
    mik__gpio_finalizer_common(
        rt, static_cast<MIKGpioState*>(JS_GetOpaque(val, mik_analog_in_class_id)));
}

static void mik__digital_in_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    auto* s = static_cast<MIKGpioState*>(JS_GetOpaque(val, mik_digital_in_class_id));
    if (!s) return;
    /* `self` is borrowed, not a counted reference, so it must not be marked. */
    JS_MarkValue(rt, s->observable, mark_func);
    JS_MarkValue(rt, s->next_fn, mark_func);
    JS_MarkValue(rt, s->complete_fn, mark_func);
}

static JSClassDef mik_digital_out_class = {
    .class_name = "DigitalOut",
    .finalizer = mik__digital_out_finalizer,
};
static JSClassDef mik_digital_in_class = {
    .class_name = "DigitalIn",
    .finalizer = mik__digital_in_finalizer,
    .gc_mark = mik__digital_in_gc_mark,
};
static JSClassDef mik_analog_in_class = {
    .class_name = "AnalogIn",
    .finalizer = mik__analog_in_finalizer,
};

/* ── Factories ───────────────────────────────────────────────────── */

static JSValue js_digital_out(JSContext* ctx, JSValueConst this_val, int argc,
                              JSValueConst* argv) {
    int gpio;
    if (mik__gpio_args(ctx, argc, argv, &gpio)) return JS_EXCEPTION;
    JSValueConst options = argc >= 2 ? argv[1] : JS_UNDEFINED;
    int initial = 0;
    if (mik__gpio_level_option(ctx, options, "initial", &initial)) return JS_EXCEPTION;

#ifdef CYW43_WL_GPIO_LED_PIN
    if (gpio == kLedGpio) {
        JSValue claim_failed = mik__gpio_claim(ctx, gpio, MIK_GPIO_OUT);
        if (!JS_IsUndefined(claim_failed)) return claim_failed;
        int err = mik__rp2_cyw43_ensure(MIK_RP2_CYW43_LED);
        if (err == PICO_OK) err = cyw43_gpio_set(&cyw43_state, CYW43_WL_GPIO_LED_PIN, initial);
        if (err != PICO_OK) {
            mik__rp2_cyw43_release(MIK_RP2_CYW43_LED);
            MIK_ReleaseGpio(gpio, s_owner_names[MIK_GPIO_OUT]);
            return mik__result_err_named(ctx, "ConfigFailed", "LED setup failed: %s",
                                         mik__rp2_cyw43_strerror(err));
        }
        return mik__gpio_new_handle(ctx, mik_digital_out_class_id, gpio, MIK_GPIO_OUT);
    }
#endif
    JSValue invalid = mik__gpio_check(ctx, gpio);
    if (!JS_IsUndefined(invalid)) return invalid;
    JSValue claim_failed = mik__gpio_claim(ctx, gpio, MIK_GPIO_OUT);
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    /* gpio_init leaves the pad an input. Pads reset with the pull-down on,
     * which wastes current while driving high. */
    gpio_init(gpio);
    gpio_disable_pulls(gpio);
    /* Level before direction, so the pad never pulses on creation. */
    gpio_put(gpio, initial);
    gpio_set_dir(gpio, GPIO_OUT);

    return mik__gpio_new_handle(ctx, mik_digital_out_class_id, gpio, MIK_GPIO_OUT);
}

static JSValue js_digital_in(JSContext* ctx, JSValueConst this_val, int argc,
                             JSValueConst* argv) {
    int gpio;
    if (mik__gpio_args(ctx, argc, argv, &gpio)) return JS_EXCEPTION;
    JSValueConst options = argc >= 2 ? argv[1] : JS_UNDEFINED;
    static const char* const pulls[] = {"none", "up", "down"};
    int pull = 0;
    if (mik__gpio_enum_option(ctx, options, "pull", pulls, 3, "'up', 'down' or 'none'", &pull))
        return JS_EXCEPTION;

    JSValue invalid = mik__gpio_check(ctx, gpio);
    if (!JS_IsUndefined(invalid)) return invalid;
    JSValue claim_failed = mik__gpio_claim(ctx, gpio, MIK_GPIO_IN);
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    gpio_init(gpio);
    gpio_set_pulls(gpio, pull == 1, pull == 2);

    return mik__gpio_new_handle(ctx, mik_digital_in_class_id, gpio, MIK_GPIO_IN);
}

static JSValue js_analog_in(JSContext* ctx, JSValueConst this_val, int argc,
                            JSValueConst* argv) {
    int gpio;
    if (mik__gpio_args(ctx, argc, argv, &gpio)) return JS_EXCEPTION;
    JSValueConst options = argc >= 2 ? argv[1] : JS_UNDEFINED;
    /* Validated for portability, then ignored: the ADC range is fixed at 0 to ADC_VREF. */
    static const char* const attens[] = {"0db", "2.5db", "6db", "11db"};
    int atten = 3;
    if (mik__gpio_enum_option(ctx, options, "attenuation", attens, 4,
                             "'0db', '2.5db', '6db' or '11db'", &atten))
        return JS_EXCEPTION;

    /* The last ADC channel is the temperature sensor, which has no GPIO pin. */
    if (gpio < static_cast<int>(ADC_BASE_PIN) ||
        gpio >= static_cast<int>(ADC_BASE_PIN + NUM_ADC_CHANNELS - 1))
        return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d is not an ADC input on %s", gpio,
                                     MIK_GetPlatform()->get_chip_name());
    JSValue claim_failed = mik__gpio_claim(ctx, gpio, MIK_GPIO_ADC);
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    static bool adc_ready = false;
    if (!adc_ready) {
        adc_init();
        adc_ready = true;
    }
    adc_gpio_init(gpio);

    return mik__gpio_new_handle(ctx, mik_analog_in_class_id, gpio, MIK_GPIO_ADC);
}

/* ── Shared methods ──────────────────────────────────────────────── */

static JSValue js_gpio_get_gpio(JSContext* ctx, JSValueConst this_val, int magic) {
    JSClassID ids[] = {mik_digital_out_class_id, mik_digital_in_class_id,
                       mik_analog_in_class_id};
    MIKGpioState* s = mik__gpio_get(ctx, this_val, ids[magic]);
    if (!s) return JS_EXCEPTION;
    return JS_NewInt32(ctx, s->gpio);
}

static JSValue js_gpio_end(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
                          int magic) {
    JSClassID ids[] = {mik_digital_out_class_id, mik_digital_in_class_id,
                       mik_analog_in_class_id};
    MIKGpioState* s = mik__gpio_get(ctx, this_val, ids[magic]);
    if (!s) return JS_EXCEPTION;
    if (s->released) return JS_UNDEFINED;
    s->released = true;
    mik__gpio_irq_off(s);
    mik__gpio_unlink_live(s);
    s->self = JS_UNDEFINED;
    mik__gpio_release(s->gpio, s->kind);
    MIK_DropHandle(ctx, this_val);

    /* Subscribers' teardowns may still use the handle; the caller holds
     * `this_val`, so it cannot be finalized during this call. */
    JSValue ret = JS_UNDEFINED;
    if (!JS_IsUndefined(s->complete_fn)) {
        ret = JS_Call(ctx, s->complete_fn, JS_UNDEFINED, 0, nullptr);
    }
    /* A subscriber's exception panics inside the multicast, so only an
     * out-of-memory error reaches here; return it to the caller. */
    if (JS_IsException(ret)) return JS_EXCEPTION;
    JS_FreeValue(ctx, ret);
    return JS_UNDEFINED;
}

/* ── DigitalOut ──────────────────────────────────────────────────── */

static JSValue js_digital_out_write(JSContext* ctx, JSValueConst this_val, int argc,
                                    JSValueConst* argv) {
    MIKGpioState* s = mik__gpio_get(ctx, this_val, mik_digital_out_class_id);
    if (!s) return JS_EXCEPTION;
    int level;
    if (argc < 1 || !mik__gpio_to_level(ctx, argv[0], &level))
        return JS_ThrowTypeError(ctx, "level must be 0 or 1");
    /* After end() the pin may belong to another owner, so a write does nothing. */
    mik__gpio_warn_after_end(s, "write() ignored");
    if (s->released) return JS_UNDEFINED;
#ifdef CYW43_WL_GPIO_LED_PIN
    if (s->gpio == kLedGpio) {
        (void)cyw43_gpio_set(&cyw43_state, CYW43_WL_GPIO_LED_PIN, level);
        return JS_UNDEFINED;
    }
#endif
    gpio_put(s->gpio, level);
    return JS_UNDEFINED;
}

/* ── DigitalIn ───────────────────────────────────────────────────── */

/* The SDK's one GPIO callback per core. Runs in interrupt context: no QuickJS,
 * no FreeRTOS calls. The SDK has already acknowledged the edge. */
static void mik__gpio_irq(uint gpio, uint32_t events) {
    s_pending[gpio].store(true, std::memory_order_relaxed);
}

static JSValue js_digital_in_read(JSContext* ctx, JSValueConst this_val, int argc,
                                  JSValueConst* argv) {
    MIKGpioState* s = mik__gpio_get(ctx, this_val, mik_digital_in_class_id);
    if (!s) return JS_EXCEPTION;
    /* Reading changes nothing, so it still reports the pad after end(). */
    mik__gpio_warn_after_end(s, "read()");
    return JS_NewInt32(ctx, gpio_get(s->gpio));
}

static JSValue js_digital_in_get_on_change(JSContext* ctx, JSValueConst this_val) {
    MIKGpioState* s = mik__gpio_get(ctx, this_val, mik_digital_in_class_id);
    if (!s) return JS_EXCEPTION;
    if (!JS_IsUndefined(s->observable)) return JS_DupValue(ctx, s->observable);

    if (mik__observable_multicast_new(ctx, &s->observable, &s->next_fn, &s->complete_fn) < 0)
        return JS_EXCEPTION;

    if (s->released) {
        /* Subscribers to a released GPIO pin complete at once. */
        JSValue ret = JS_Call(ctx, s->complete_fn, JS_UNDEFINED, 0, nullptr);
        if (JS_IsException(ret)) return JS_EXCEPTION;
        JS_FreeValue(ctx, ret);
        return JS_DupValue(ctx, s->observable);
    }

    s->last_emitted = gpio_get(s->gpio);
    s_pending[s->gpio].store(false, std::memory_order_relaxed);
    /* Sets the callback, clears stale edges, then enables the pin and IO_IRQ_BANK0. */
    gpio_set_irq_enabled_with_callback(s->gpio, MIK__GPIO_EDGES, true, mik__gpio_irq);
    s->irq_on = true;
    s->ctx = ctx;
    s->self = this_val;
    s->next_live = s_live_head;
    s_live_head = s;
    return JS_DupValue(ctx, s->observable);
}

/* ── AnalogIn ────────────────────────────────────────────────────── */

static JSValue js_analog_in_read(JSContext* ctx, JSValueConst this_val, int argc,
                                 JSValueConst* argv) {
    MIKGpioState* s = mik__gpio_get(ctx, this_val, mik_analog_in_class_id);
    if (!s) return JS_EXCEPTION;
    /* Like a digital read, this still reads the pin after end(). */
    mik__gpio_warn_after_end(s, "read()");
    adc_select_input(s->gpio - ADC_BASE_PIN);
    return mik__result_ok(ctx, JS_NewInt32(ctx, adc_read()));
}

static JSValue js_analog_in_read_millivolts(JSContext* ctx, JSValueConst this_val, int argc,
                                            JSValueConst* argv) {
    MIKGpioState* s = mik__gpio_get(ctx, this_val, mik_analog_in_class_id);
    if (!s) return JS_EXCEPTION;
    mik__gpio_warn_after_end(s, "readMillivolts()");
    /* The ADC has no calibration data, and ADC_VREF depends on the board. */
    return mik__result_err_tag(ctx, "CalibrationUnavailable");
}

/* ── Prototypes ──────────────────────────────────────────────────── */

#define MIK__GPIO_COMMON(kind)                                                     \
    JS_CGETSET_MAGIC_DEF("gpio", js_gpio_get_gpio, nullptr, kind),                   \
    MIK_CFUNC_MAGIC_DEF("end", 0, js_gpio_end, kind)

static const JSCFunctionListEntry mik_digital_out_proto_funcs[] = {
    MIK__GPIO_COMMON(MIK_GPIO_OUT),
    MIK_CFUNC_DEF("write", 1, js_digital_out_write),
};

static const JSCFunctionListEntry mik_digital_in_proto_funcs[] = {
    MIK__GPIO_COMMON(MIK_GPIO_IN),
    MIK_CFUNC_DEF("read", 0, js_digital_in_read),
    JS_CGETSET_DEF("onChange", js_digital_in_get_on_change, nullptr),
};

static const JSCFunctionListEntry mik_analog_in_proto_funcs[] = {
    MIK__GPIO_COMMON(MIK_GPIO_ADC),
    MIK_CFUNC_DEF("read", 0, js_analog_in_read),
    MIK_CFUNC_DEF("readMillivolts", 0, js_analog_in_read_millivolts),
};

/* ── Module ──────────────────────────────────────────────────────── */

static void mik__gpio_class_init(JSContext* ctx, JSClassID* id, const JSClassDef* def,
                                const JSCFunctionListEntry* funcs, int count) {
    JSRuntime* rt = JS_GetRuntime(ctx);
    MIK_NewClassID(rt, id);
    JS_NewClass(rt, *id, def);
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, funcs, count);
    JS_SetClassProto(ctx, *id, proto);
}

static int mik__gpio_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "DigitalOut",
                       JS_NewCFunction(ctx, js_digital_out, "DigitalOut", 2));
    JS_SetModuleExport(ctx, m, "DigitalIn", JS_NewCFunction(ctx, js_digital_in, "DigitalIn", 2));
    JS_SetModuleExport(ctx, m, "AnalogIn", JS_NewCFunction(ctx, js_analog_in, "AnalogIn", 2));
    return 0;
}

static JSModuleDef* mik__gpio_init(JSContext* ctx) {
    mik__gpio_class_init(ctx, &mik_digital_out_class_id, &mik_digital_out_class,
                        mik_digital_out_proto_funcs, countof(mik_digital_out_proto_funcs));
    mik__gpio_class_init(ctx, &mik_digital_in_class_id, &mik_digital_in_class,
                        mik_digital_in_proto_funcs, countof(mik_digital_in_proto_funcs));
    mik__gpio_class_init(ctx, &mik_analog_in_class_id, &mik_analog_in_class,
                        mik_analog_in_proto_funcs, countof(mik_analog_in_proto_funcs));

    JSModuleDef* m = JS_NewCModule(ctx, "mikro/gpio", mik__gpio_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "DigitalOut");
    JS_AddModuleExport(ctx, m, "DigitalIn");
    JS_AddModuleExport(ctx, m, "AnalogIn");
    return m;
}

/* ── Event loop: edge delivery ───────────────────────────────────── */

static void mik__gpio_consume(JSContext* ctx) {
    bool any = false;
    for (MIKGpioState* s = s_live_head; s; s = s->next_live) {
        if (s->ctx == ctx && s_pending[s->gpio].load(std::memory_order_relaxed)) any = true;
    }
    if (!any) return;

    /* Emitting runs JS that may end() any handle, so walk a snapshot. */
    std::vector<JSValue> handles;
    for (MIKGpioState* s = s_live_head; s; s = s->next_live) {
        if (s->ctx == ctx) handles.push_back(JS_DupValue(ctx, s->self));
    }
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    for (JSValue h : handles) {
        auto* s = static_cast<MIKGpioState*>(JS_GetOpaque(h, mik_digital_in_class_id));
        /* Once a stop is requested, deliver nothing more; still drop every reference. */
        if (!(mik_rt && MIK_IsStopRequested(mik_rt)) && !s->released &&
            s_pending[s->gpio].load(std::memory_order_relaxed)) {
            /* Clear, then read: an edge in between sets the flag again. */
            s_pending[s->gpio].store(false, std::memory_order_relaxed);
            int level = gpio_get(s->gpio);
            if (level != s->last_emitted) {
                s->last_emitted = level;
                JSValue arg = JS_NewInt32(ctx, level);
                JSValue ret = JS_Call(ctx, s->next_fn, JS_UNDEFINED, 1, &arg);
                if (JS_IsException(ret)) {
                    /* Same path as a failed timer callback in mik__timers_consume. */
                    if (mik_rt && mik_rt->error_handler_fn && JS_HasException(ctx)) {
                        JSValue exc = JS_GetException(ctx);
                        mik_rt->error_handler_fn(ctx, exc, mik_rt->error_handler_opaque);
                        JS_Throw(ctx, exc);
                    }
                    mik_dump_error(ctx);
                    if (mik_rt) MIK_Stop(mik_rt);
                }
                JS_FreeValue(ctx, ret);
            }
        }
        JS_FreeValue(ctx, h);
    }
}

/* ── Light-sleep wake ────────────────────────────────────────────── */

void mik__gpio_rp2_wake_done(void) {
    bool any = false;
    for (MIKGpioState* s = s_live_head; s; s = s->next_live) {
        if (!s->irq_on) continue;
        /* A timer-only sleep stops the IO bank clock and loses edges; let the consumer compare. */
        s_pending[s->gpio].store(true, std::memory_order_relaxed);
        any = true;
    }
    if (any) MIK_Wake();
}

/* Runtime teardown: stop event delivery. MIK_FreeRuntime then releases the
 * kept handles, whose finalizers release their GPIO pins. */
static void mik__gpio_destroy(JSContext* ctx) {
    for (MIKGpioState** p = &s_live_head; *p;) {
        MIKGpioState* s = *p;
        if (s->ctx != ctx) {
            p = &s->next_live;
            continue;
        }
        *p = s->next_live;
        s->next_live = nullptr;
        mik__gpio_irq_off(s);
        s->self = JS_UNDEFINED;
    }
}

MIK__REGISTER_PUBLIC_MODULE(gpio, "mikro/gpio", mik__gpio_init, mik__gpio_consume,
                            mik__gpio_destroy)
