/**
 * mikro/pwm for RP2: the contract of the ESP32 module (mik_pwm.cpp in
 * @mikrojs/firmware) on the Pico SDK. Each GPIO pin has a fixed PWM slice and
 * channel, and the two channels of a slice share its frequency. There is no
 * hardware fade: the loop consumer steps the level from the elapsed time.
 */

#include <cmath>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pwm.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "pico/time.h"

#define MIK_PWM_MAX_PENDING_FADES 8
/* Longest period in counter steps. One less than the 16-bit counter range, so
 * a level of top + 1 (always high) still fits the 16-bit compare register. */
#define MIK_PWM_MAX_COUNTS 65535u
/* Largest clock divider, in 1/16 steps (255 + 15/16). */
#define MIK_PWM_MAX_DIV16 4095u

static JSClassID mik_pwm_class_id;

/* ── Slice pool ────────────────────────────────────────────────────── */

/* The app restarts in process, so the finalizers clear these for the next runtime. */
static uint8_t s_slice_chans[NUM_PWM_SLICES];  // bitmask of channels in use
static int8_t s_slice_gpio[NUM_PWM_SLICES][2];
static uint32_t s_slice_freq[NUM_PWM_SLICES];
static uint16_t s_slice_top[NUM_PWM_SLICES];

/* ── Timing helper ─────────────────────────────────────────────────── */

/* Configures `slice` for `freq` with the smallest divider, which leaves the
 * most counter steps per period (the best duty resolution). */
static void mik__pwm_set_timing(uint slice, uint32_t freq) {
    uint64_t clk16 = static_cast<uint64_t>(clock_get_hz(clk_sys)) * 16;
    uint64_t div16 = (clk16 + uint64_t{freq} * MIK_PWM_MAX_COUNTS - 1) /
                     (uint64_t{freq} * MIK_PWM_MAX_COUNTS);
    if (div16 < 16) div16 = 16;
    uint64_t counts = (clk16 + div16 * freq / 2) / (div16 * freq);
    pwm_set_clkdiv_int_frac4(slice, static_cast<uint8_t>(div16 >> 4),
                             static_cast<uint8_t>(div16 & 15));
    pwm_set_wrap(slice, static_cast<uint16_t>(counts - 1));
    s_slice_freq[slice] = freq;
    s_slice_top[slice] = static_cast<uint16_t>(counts - 1);
}

/* Lowest frequency the slowest divider and the full counter reach, rounded up. */
static uint32_t mik__pwm_min_freq() {
    uint64_t clk16 = static_cast<uint64_t>(clock_get_hz(clk_sys)) * 16;
    uint64_t slowest = uint64_t{MIK_PWM_MAX_DIV16} * MIK_PWM_MAX_COUNTS;
    return static_cast<uint32_t>((clk16 + slowest - 1) / slowest);
}

/* ── Per-instance state ────────────────────────────────────────────── */

typedef struct {
    int gpio;
    uint slice;
    uint chan;
    uint32_t freq;
    double duty;    // 0.0–1.0; a fade's target while it runs
    double output;  // duty on the pin now
    bool active;
    bool warned_after_end;
} MIKPwmState;

/* ── Fade tracking ─────────────────────────────────────────────────── */

struct MIKPwmFadePending {
    MIKPwmState* s;  // nullptr once the handle is finalized: settle with ok()
    MIKPromise promise;
    double from;
    double to;
    uint64_t start_us;
    uint64_t duration_us;
};

/* Dynamic module data slot, allocated on first import */
static int mik__pwm_slot = -1;

/* Helper to access PWM module state from runtime */
static inline MIKPwmFadePending*& mik__pwm_fades(MIKRuntime* rt) {
    return reinterpret_cast<MIKPwmFadePending*&>(rt->module_data[mik__pwm_slot]);
}

/* The handle's fade that is still running, or nullptr. */
static MIKPwmFadePending* mik__pwm_running_fade(MIKRuntime* mik_rt, MIKPwmState* s) {
    MIKPwmFadePending* fades = mik_rt ? mik__pwm_fades(mik_rt) : nullptr;
    if (!fades) return nullptr;
    for (int i = 0; i < MIK_PWM_MAX_PENDING_FADES; i++) {
        if (!JS_IsUndefined(fades[i].promise.p) && fades[i].s == s) return &fades[i];
    }
    return nullptr;
}

/* Resolves the handle's running fade, if any, with ok() where it stands. */
static void mik__pwm_cancel_fade(JSContext* ctx, MIKPwmState* s) {
    MIKPwmFadePending* fade = mik__pwm_running_fade(MIK_GetRuntime(ctx), s);
    if (!fade) return;
    JSValue ok = mik__result_ok_void(ctx);
    MIK_ResolvePromise(ctx, &fade->promise, 1, &ok);
    MIK_ClearPromise(ctx, &fade->promise);
    fade->s = nullptr;
}

/* ── Helpers ───────────────────────────────────────────────────────── */

static MIKPwmState* mik__pwm_get(JSContext* ctx, JSValue this_val) {
    return static_cast<MIKPwmState*>(JS_GetOpaque2(ctx, this_val, mik_pwm_class_id));
}

/* Sets the channel's compare level; duty 1 is top + 1, always high. */
static void mik__pwm_output(MIKPwmState* s, double duty) {
    uint32_t steps = s_slice_top[s->slice] + 1u;
    pwm_set_chan_level(s->slice, s->chan, static_cast<uint16_t>(std::lround(duty * steps)));
    s->output = duty;
}

/* Stops the output and returns the channel, slice and GPIO pin. */
static void mik__pwm_release(MIKPwmState* s) {
    gpio_deinit(s->gpio);
    gpio_set_pulls(s->gpio, false, true);
    pwm_set_chan_level(s->slice, s->chan, 0);
    s_slice_chans[s->slice] &= ~(1u << s->chan);
    if (!s_slice_chans[s->slice]) pwm_set_enabled(s->slice, false);
    MIK_ReleaseGpio(s->gpio, "Pwm");
    s->active = false;
}

/* True when the handle was ended; the first such call prints a warning. */
static bool mik__pwm_ended(MIKPwmState* s, const char* call) {
    if (s->active) return false;
    mik__warn_after_end(&s->warned_after_end, "Pwm", s->gpio, call, "pin");
    return true;
}

/* The upper bound is the ESP32's; the lower one is the slowest this clock reaches. */
static JSValue mik__pwm_check_freq(JSContext* ctx, double freq) {
    uint32_t min = mik__pwm_min_freq();
    if (freq >= min && freq <= 40000000) return JS_UNDEFINED;
    return mik__result_err_named(ctx, "InvalidParam",
                                 "freq must be %u to 40000000 Hz on %s, got %g",
                                 static_cast<unsigned>(min), MIK_GetPlatform()->get_chip_name(),
                                 freq);
}

static JSValue mik__pwm_check_duty(JSContext* ctx, const char* name, double duty) {
    if (duty >= 0.0 && duty <= 1.0) return JS_UNDEFINED;
    return mik__result_err_named(ctx, "InvalidParam", "%s must be 0 to 1, got %g", name, duty);
}

/* The NoTimer Result when the slice's other channel runs at another frequency,
 * else JS_UNDEFINED. */
static JSValue mik__pwm_check_shared(JSContext* ctx, int gpio, uint slice, uint chan,
                                     uint32_t freq) {
    if (!(s_slice_chans[slice] & (1u << (chan ^ 1))) || s_slice_freq[slice] == freq)
        return JS_UNDEFINED;
    return mik__result_err_named(ctx, "NoTimer",
                                 "GPIO %d shares PWM slice %u with GPIO %d, which runs at %u Hz",
                                 gpio, slice, s_slice_gpio[slice][chan ^ 1],
                                 static_cast<unsigned>(s_slice_freq[slice]));
}

/* ── Finalizer ─────────────────────────────────────────────────────── */

static void mik__pwm_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKPwmState*>(JS_GetOpaque(val, mik_pwm_class_id));
    if (!s) return;
    if (s->active) {
        auto* mik_rt = static_cast<MIKRuntime*>(JS_GetRuntimeOpaque(rt));
        MIKPwmFadePending* fade = mik__pwm_running_fade(mik_rt, s);
        /* No ctx here: detach the slot and the loop consumer settles it. */
        if (fade) fade->s = nullptr;
        mik__pwm_release(s);
    }
    free(s);
}

static JSClassDef mik_pwm_class = {
    .class_name = "Pwm",
    .finalizer = mik__pwm_finalizer,
};

/* ── Factory ───────────────────────────────────────────────────────── */

/* Pwm(gpio, {freq, duty?}) → Result<Pwm, PwmError> */
static JSValue js_pwm(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t gpio;
    JSValueConst options;
    double freq;
    double duty = 0.0;
    if (mik__to_int_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, "gpio", &gpio) ||
        mik__options_arg(ctx, argc, argv, 1, true, &options) ||
        mik__number_option(ctx, options, "freq", true, &freq) ||
        mik__number_option(ctx, options, "duty", false, &duty))
        return JS_EXCEPTION;

    JSValue invalid = mik__pwm_check_freq(ctx, freq);
    if (JS_IsUndefined(invalid)) invalid = mik__pwm_check_duty(ctx, "duty", duty);
    if (!JS_IsUndefined(invalid)) return invalid;
    if (gpio < 0 || gpio >= static_cast<int>(NUM_BANK0_GPIOS))
        return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s", gpio,
                                     MIK_GetPlatform()->get_chip_name());
    const int gpios[] = {gpio};
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, 1, "Pwm");
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    uint slice = pwm_gpio_to_slice_num(gpio);
    uint chan = pwm_gpio_to_channel(gpio);
    auto hz = static_cast<uint32_t>(freq);
    /* GPIO n and n + 16 drive the same channel. */
    if (s_slice_chans[slice] & (1u << chan)) {
        MIK_ReleaseGpio(gpio, "Pwm");
        return mik__result_err_named(ctx, "NoChannel",
                                     "GPIO %d shares PWM channel %u%c with GPIO %d", gpio, slice,
                                     'A' + chan, s_slice_gpio[slice][chan]);
    }
    invalid = mik__pwm_check_shared(ctx, gpio, slice, chan, hz);
    if (!JS_IsUndefined(invalid)) {
        MIK_ReleaseGpio(gpio, "Pwm");
        return invalid;
    }

    auto* s = static_cast<MIKPwmState*>(calloc(1, sizeof(MIKPwmState)));
    if (!s) {
        MIK_ReleaseGpio(gpio, "Pwm");
        return mik__panic_oom(ctx, "pwm state");
    }
    s->gpio = gpio;
    s->slice = slice;
    s->chan = chan;
    s->freq = hz;
    s->duty = duty;
    s->active = true;

    /* A running slice keeps its counter, so the other channel does not glitch. */
    if (!s_slice_chans[slice]) {
        pwm_config cfg = pwm_get_default_config();
        pwm_init(slice, &cfg, false);
        mik__pwm_set_timing(slice, hz);
    }
    s_slice_chans[slice] |= 1u << chan;
    s_slice_gpio[slice][chan] = static_cast<int8_t>(gpio);
    mik__pwm_output(s, duty);
    pwm_set_enabled(slice, true);
    gpio_set_function(gpio, GPIO_FUNC_PWM);

    JSValue obj = JS_NewObjectClass(ctx, mik_pwm_class_id);
    if (JS_IsException(obj)) {
        mik__pwm_release(s);
        free(s);
        return obj;
    }
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* ── Methods ───────────────────────────────────────────────────────── */

static JSValue js_pwm_duty(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__pwm_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    bool set = argc > 0 && !JS_IsUndefined(argv[0]);
    double duty = 0.0;
    if (set && mik__to_number_arg(ctx, argv[0], "duty", &duty)) return JS_EXCEPTION;
    if (mik__pwm_ended(s, "duty()") || !set) {
        return set ? mik__result_ok_void(ctx) : mik__result_ok(ctx, JS_NewFloat64(ctx, s->duty));
    }

    JSValue invalid = mik__pwm_check_duty(ctx, "duty", duty);
    if (!JS_IsUndefined(invalid)) return invalid;

    /* A fade would overwrite the level on the next loop pass. */
    mik__pwm_cancel_fade(ctx, s);
    mik__pwm_output(s, duty);
    s->duty = duty;
    return mik__result_ok_void(ctx);
}

static JSValue js_pwm_freq(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__pwm_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    bool set = argc > 0 && !JS_IsUndefined(argv[0]);
    double freq = 0.0;
    if (set && mik__to_number_arg(ctx, argv[0], "freq", &freq)) return JS_EXCEPTION;
    if (mik__pwm_ended(s, "freq()") || !set) {
        return set ? mik__result_ok_void(ctx)
                   : mik__result_ok(ctx, JS_NewFloat64(ctx, static_cast<double>(s->freq)));
    }

    JSValue invalid = mik__pwm_check_freq(ctx, freq);
    if (!JS_IsUndefined(invalid)) return invalid;

    auto hz = static_cast<uint32_t>(freq);
    invalid = mik__pwm_check_shared(ctx, s->gpio, s->slice, s->chan, hz);
    if (!JS_IsUndefined(invalid)) return invalid;

    mik__pwm_set_timing(s->slice, hz);
    s->freq = hz;
    /* Re-apply duty at new resolution */
    mik__pwm_output(s, s->output);
    return mik__result_ok_void(ctx);
}

/* A promise already resolved with `result`, which it takes. */
static JSValue mik__pwm_resolved(JSContext* ctx, JSValue result) {
    if (JS_IsException(result)) return JS_EXCEPTION;
    return MIK_NewResolvedPromise(ctx, 1, &result);
}

/* fade(targetDuty, durationMs) → Promise<Result<void, PwmError>> */
static JSValue js_pwm_fade(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__pwm_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    double target;
    double duration_ms;
    if (mik__to_number_arg(ctx, argv[0], "targetDuty", &target) ||
        mik__to_number_arg(ctx, argv[1], "durationMs", &duration_ms))
        return JS_EXCEPTION;
    if (mik__pwm_ended(s, "fade()")) return mik__pwm_resolved(ctx, mik__result_ok_void(ctx));

    JSValue invalid = mik__pwm_check_duty(ctx, "targetDuty", target);
    if (JS_IsUndefined(invalid) && !(duration_ms >= 0 && duration_ms <= INT32_MAX))
        invalid = mik__result_err_named(ctx, "InvalidParam", "durationMs must be 0 or more, got %g",
                                        duration_ms);
    if (!JS_IsUndefined(invalid)) return mik__pwm_resolved(ctx, invalid);

    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);

    /* Allocate fade tracking entry */
    auto* fades = mik__pwm_fades(mik_rt);
    if (!fades) {
        fades = static_cast<MIKPwmFadePending*>(
            calloc(MIK_PWM_MAX_PENDING_FADES, sizeof(MIKPwmFadePending)));
        if (!fades) {
            return mik__panic_oom(ctx, "pwm fade queue");
        }
        for (int j = 0; j < MIK_PWM_MAX_PENDING_FADES; j++) {
            MIK_ClearPromise(ctx, &fades[j].promise);
        }
        mik__pwm_fades(mik_rt) = fades;
    }

    /* The new fade starts where a running one stands; that one resolves with ok(). */
    mik__pwm_cancel_fade(ctx, s);

    /* Find free slot */
    int slot = -1;
    for (int i = 0; i < MIK_PWM_MAX_PENDING_FADES; i++) {
        if (!MIK_IsPromisePending(ctx, &fades[i].promise)) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return mik__pwm_resolved(ctx, mik__result_err_named(ctx, "FadeFailed",
                                                            "too many pending fades (max %d)",
                                                            MIK_PWM_MAX_PENDING_FADES));

    JSValue promise = MIK_InitPromise(ctx, &fades[slot].promise);
    if (JS_IsException(promise)) {
        MIK_ClearPromise(ctx, &fades[slot].promise);
        return JS_EXCEPTION;
    }
    fades[slot].s = s;
    fades[slot].from = s->output;
    fades[slot].to = target;
    fades[slot].start_us = time_us_64();
    fades[slot].duration_us = static_cast<uint64_t>(duration_ms * 1000);

    /* Update duty to target (will be accurate once fade completes) */
    s->duty = target;
    return promise;
}

/* end() — stops the output; a fade in progress resolves with ok() */
static JSValue js_pwm_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__pwm_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (!s->active) return JS_UNDEFINED;

    mik__pwm_cancel_fade(ctx, s);
    mik__pwm_release(s);
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

/* ── Prototype ─────────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik_pwm_proto_funcs[] = {
    MIK_CFUNC_DEF("duty", 1, js_pwm_duty),
    MIK_CFUNC_DEF("freq", 1, js_pwm_freq),
    MIK_CFUNC_DEF("fade", 2, js_pwm_fade),
    MIK_CFUNC_DEF("end", 0, js_pwm_end),
};

/* ── Module init ───────────────────────────────────────────────────── */

static int mik__pwm_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "Pwm", JS_NewCFunction(ctx, js_pwm, "Pwm", 2));
    return 0;
}

static JSModuleDef* mik__pwm_init(JSContext* ctx) {
    if (mik__pwm_slot < 0) mik__pwm_slot = MIK_ReserveModuleSlot();

    JSRuntime* rt = JS_GetRuntime(ctx);

    /* Register class (once per runtime) */
    MIK_NewClassID(rt, &mik_pwm_class_id);
    JS_NewClass(rt, mik_pwm_class_id, &mik_pwm_class);

    /* Create prototype with methods */
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik_pwm_proto_funcs, countof(mik_pwm_proto_funcs));
    JS_SetClassProto(ctx, mik_pwm_class_id, proto); /* consumed */

    /* Register module */
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/pwm", mik__pwm_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "Pwm");
    return m;
}

/* ── Event loop: fade steps ────────────────────────────────────────── */

/* Moves each fade to where its elapsed time puts it and resolves the finished ones. */
static void mik__pwm_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* fades = mik__pwm_fades(mik_rt);
    if (!fades) return;

    uint64_t now = time_us_64();
    for (int i = 0; i < MIK_PWM_MAX_PENDING_FADES; i++) {
        MIKPwmFadePending* f = &fades[i];
        if (!MIK_IsPromisePending(ctx, &f->promise)) continue;
        bool done = !f->s || now - f->start_us >= f->duration_us;
        if (f->s) {
            double t = done ? 1.0
                            : static_cast<double>(now - f->start_us) /
                                  static_cast<double>(f->duration_us);
            mik__pwm_output(f->s, f->from + (f->to - f->from) * t);
        }
        if (!done) continue;

        JSValue ok = mik__result_ok_void(ctx);
        MIK_ResolvePromise(ctx, &f->promise, 1, &ok);
        MIK_ClearPromise(ctx, &f->promise);
        f->s = nullptr;
    }
}

static void mik__pwm_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* fades = mik__pwm_fades(mik_rt);
    if (!fades) return;

    /* Destroy runs before finalizers, which then find no fade to detach. */
    for (int i = 0; i < MIK_PWM_MAX_PENDING_FADES; i++) {
        if (MIK_IsPromisePending(ctx, &fades[i].promise)) MIK_FreePromise(ctx, &fades[i].promise);
    }

    free(fades);
    mik__pwm_fades(mik_rt) = nullptr;
}

MIK__REGISTER_PUBLIC_MODULE(pwm, "mikro/pwm", mik__pwm_init, mik__pwm_consume, mik__pwm_destroy)
