/* native:mikro/sleep for the RP2350.
 *
 * Deep sleep powers the switched core off through the power manager, keeping
 * SRAM bank 0 (where rtcStorage lives), and the chip boots again when the
 * always-on timer's alarm or one of up to four GPIO pins wakes it. Light sleep
 * follows MicroPython's rp2 port: the chip drops to the 12 MHz crystal with
 * the PLLs off, the core stops until the hardware timer or a GPIO level wakes
 * it, then the clocks come back and the app carries on. USB drops in both, so
 * the host sees an unplug, as on the ESP32. */

#include <cmath>
#include <cstring>

#include "FreeRTOS.h"
#include "task.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pll.h"
#include "hardware/powman.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/structs/rosc.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/systick.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/watchdog.h"
#include "pico/runtime_init.h"

#include "boot/rp2_boot.h"
#include "gpio/rp2_gpio.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "rp2_cdc.h"
#include "rp2_identity.h"
#include "rp2_sleep.h"
#if CYW43_LWIP
#include "rp2_cyw43.h"
#endif

/* The power manager's GPIO wake inputs (pwrup0..3). */
#define MIK_RP2_WAKE_SLOTS 4

/* powman scratch[0] across deep sleep: the magic in the top half, then one bit
 * per wake slot that ext1 (rather than ext0) configured. */
static constexpr uint32_t kWakeMagic = 0x51ee0000u;
/* last_swcore_pwrup has one bit per power-up request, not the index its
 * register description suggests: bit 0 is a chip reset, bits 1-4 the GPIO wake
 * slots, bit 6 the timer alarm. */
static constexpr uint32_t kPwrupAlarmBit = 1u << 6;

static const char* s_wakeup_cause = "undefined";
static int64_t s_rtc_offset_us = 0;

/* ── Always-on timer ─────────────────────────────────────────────────── */

/* The low-power oscillator against clk_ref (the crystal), to 1/32 kHz. */
static uint32_t mik__rp2_lposc_hz(void) {
    fc_hw_t* fc = &clocks_hw->fc0;
    while (fc->status & CLOCKS_FC0_STATUS_RUNNING_BITS) tight_loop_contents();
    fc->ref_khz = clock_get_hz(clk_ref) / 1000;
    fc->interval = 15; /* the longest count: about 32 ms */
    fc->min_khz = 0;
    fc->max_khz = 0xffffffff;
    fc->src = CLOCKS_FC0_SRC_VALUE_LPOSC_CLKSRC;
    while (!(fc->status & CLOCKS_FC0_STATUS_DONE_BITS)) tight_loop_contents();
    uint32_t r = fc->result;
    return (r >> CLOCKS_FC0_RESULT_KHZ_LSB) * 1000 + (r & CLOCKS_FC0_RESULT_FRAC_BITS) * 1000 / 32;
}

void mik__rp2_rtc_start(void) {
    /* What ended the last deep sleep, read before anything touches powman. */
    uint32_t tag = powman_hw->scratch[0];
    powman_hw->scratch[0] = 0;
    if (strcmp(mik__rp2_get_reset_reason(), "deep-sleep") == 0) {
        uint32_t src = powman_hw->last_swcore_pwrup;
        if (src & kPwrupAlarmBit) {
            s_wakeup_cause = "timer";
        } else if ((tag & 0xffff0000u) == kWakeMagic) {
            for (int slot = 0; slot < MIK_RP2_WAKE_SLOTS; slot++) {
                if (src & (1u << (slot + 1))) {
                    s_wakeup_cause = (tag & (1u << slot)) ? "ext1" : "ext0";
                    break;
                }
            }
        }
    }
    /* A wake pin still at its level would keep the next deep sleep from starting. */
    powman_disable_all_wakeups();
    /* The crystal stops in deep sleep, so the timer counts the low-power
     * oscillator, measured when it starts: it is a few percent off 32.768 kHz.
     * A running timer is left alone; a read right after restarting one returns 0. */
    if (!powman_timer_is_running()) {
        powman_timer_set_1khz_tick_source_lposc_with_hz(mik__rp2_lposc_hz());
        powman_timer_set_ms(0);
        powman_timer_start();
    }
    s_rtc_offset_us = static_cast<int64_t>(powman_timer_get_ms()) * 1000 -
                      static_cast<int64_t>(time_us_64());
}

int64_t mik__rp2_rtc_us(void) {
    return s_rtc_offset_us + static_cast<int64_t>(time_us_64());
}

const char* mik__rp2_get_wakeup_cause(void) {
    return s_wakeup_cause;
}

void mik__rp2_clear_wakeup_cause(void) {
    s_wakeup_cause = "undefined";
}

/* ── Wake sources ────────────────────────────────────────────────────── */

struct MIKRp2Wake {
    double timer_ms = -1; /* none */
    /* Light sleep. */
    int gpio = -1;
    bool gpio_high = false;
    /* Deep sleep: one power manager slot per pin. */
    int pins[MIK_RP2_WAKE_SLOTS] = {};
    bool pin_high[MIK_RP2_WAKE_SLOTS] = {};
    uint32_t ext1_slots = 0;
    int pin_count = 0;
};

static constexpr double kMaxTimerMs = 9007199254740.0; /* 2^53 µs */

static bool mik__read_timer(JSContext* ctx, JSValue sources, MIKRp2Wake* w) {
    JSValue v = JS_GetPropertyStr(ctx, sources, "timer");
    bool ok = true;
    if (!JS_IsUndefined(v)) {
        if (JS_ToFloat64(ctx, &w->timer_ms, v)) {
            ok = false;
        } else if (!(w->timer_ms >= 0 && std::isfinite(w->timer_ms))) {
            JS_ThrowRangeError(ctx, "timer must be a finite number >= 0");
            ok = false;
        } else if (w->timer_ms > kMaxTimerMs) {
            /* Keeps the microsecond count, and the deadline after it, in range. */
            JS_ThrowRangeError(ctx, "timer must be at most %.0f ms", kMaxTimerMs);
            ok = false;
        }
    }
    JS_FreeValue(ctx, v);
    return ok;
}

static bool mik__read_level(JSContext* ctx, JSValue obj, const char* key, bool* high) {
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    const char* s = JS_ToCString(ctx, v);
    JS_FreeValue(ctx, v);
    if (!s) return false;
    bool ok = true;
    if (strcmp(s, "high") == 0) {
        *high = true;
    } else if (strcmp(s, "low") == 0) {
        *high = false;
    } else {
        JS_ThrowRangeError(ctx, "%s must be 'high' or 'low'", key);
        ok = false;
    }
    JS_FreeCString(ctx, s);
    return ok;
}

/* Frees `v`. */
static bool mik__read_gpio(JSContext* ctx, JSValue v, const char* name, int* gpio) {
    bool ok = JS_IsNumber(v);
    int32_t n = 0;
    if (!ok) {
        JS_ThrowTypeError(ctx, "%s must be a number", name);
    } else if (JS_ToInt32(ctx, &n, v)) {
        ok = false;
    } else if (n < 0 || n >= static_cast<int32_t>(NUM_BANK0_GPIOS)) {
        JS_ThrowRangeError(ctx, "GPIO %d does not exist on %s", n, MIK_GetPlatform()->get_chip_name());
        ok = false;
    }
    JS_FreeValue(ctx, v);
    *gpio = n;
    return ok;
}

static bool mik__add_wake_pin(JSContext* ctx, MIKRp2Wake* w, int gpio, bool high, bool ext1) {
    if (w->pin_count == MIK_RP2_WAKE_SLOTS) {
        JS_ThrowRangeError(ctx, "rp2350 wakes from deep sleep on at most %d GPIO pins",
                           MIK_RP2_WAKE_SLOTS);
        return false;
    }
    if (ext1) w->ext1_slots |= 1u << w->pin_count;
    w->pins[w->pin_count] = gpio;
    w->pin_high[w->pin_count] = high;
    w->pin_count++;
    return true;
}

static bool mik__read_ext0(JSContext* ctx, JSValue sources, MIKRp2Wake* w) {
    JSValue ext0 = JS_GetPropertyStr(ctx, sources, "ext0");
    if (JS_IsUndefined(ext0)) return true;
    int gpio = 0;
    bool high = false;
    bool ok = mik__read_gpio(ctx, JS_GetPropertyStr(ctx, ext0, "gpio"), "ext0.gpio", &gpio) &&
              mik__read_level(ctx, ext0, "level", &high) &&
              mik__add_wake_pin(ctx, w, gpio, high, false);
    JS_FreeValue(ctx, ext0);
    return ok;
}

static bool mik__read_ext1(JSContext* ctx, JSValue sources, MIKRp2Wake* w) {
    JSValue ext1 = JS_GetPropertyStr(ctx, sources, "ext1");
    if (JS_IsUndefined(ext1)) return true;

    bool ok = true;
    bool high = false;
    JSValue mode_val = JS_GetPropertyStr(ctx, ext1, "mode");
    const char* mode = JS_ToCString(ctx, mode_val);
    JS_FreeValue(ctx, mode_val);
    if (!mode) {
        ok = false;
    } else {
        /* Each pin has its own slot, so any-low works with several pins,
         * which the ESP32 cannot do. */
        if (strcmp(mode, "any-high") == 0) {
            high = true;
        } else if (strcmp(mode, "any-low") != 0) {
            JS_ThrowRangeError(ctx, "ext1.mode must be 'any-low' or 'any-high'");
            ok = false;
        }
        JS_FreeCString(ctx, mode);
    }

    JSValue pins = JS_GetPropertyStr(ctx, ext1, "gpios");
    uint32_t count = 0;
    if (ok && !JS_IsArray(pins)) {
        JS_ThrowTypeError(ctx, "ext1.gpios must be an array");
        ok = false;
    }
    if (ok) {
        JSValue len = JS_GetPropertyStr(ctx, pins, "length");
        ok = !JS_ToUint32(ctx, &count, len);
        JS_FreeValue(ctx, len);
    }
    for (uint32_t i = 0; ok && i < count; i++) {
        int gpio = 0;
        ok = mik__read_gpio(ctx, JS_GetPropertyUint32(ctx, pins, i), "ext1.gpios[]", &gpio) &&
             mik__add_wake_pin(ctx, w, gpio, high, true);
    }
    JS_FreeValue(ctx, pins);
    JS_FreeValue(ctx, ext1);
    return ok;
}

static bool mik__read_light_gpio(JSContext* ctx, JSValue sources, MIKRp2Wake* w) {
    JSValue v = JS_GetPropertyStr(ctx, sources, "gpio");
    if (JS_IsUndefined(v)) return true;
    return mik__read_gpio(ctx, v, "gpio", &w->gpio) &&
           mik__read_level(ctx, sources, "level", &w->gpio_high);
}

static bool mik__check_sources(JSContext* ctx, JSValue sources) {
    if (JS_IsObject(sources)) return true;
    JS_ThrowTypeError(ctx, "wakeup sources must be an object");
    return false;
}

/* ── Deep sleep ──────────────────────────────────────────────────────── */

/* Power the switched core off until a wake source fires; the chip then boots
 * again. Returns a PICO_ERROR_* only before anything was torn down. */
static int mik__rp2_enter_deep_sleep(const MIKRp2Wake& w) {
    powman_disable_all_wakeups();
    /* A pull away from the wake level keeps a floating pin from waking the chip.
     * The power manager latches even a brief level, so the pins settle first:
     * one the app just released is still at its old pull. */
    for (int i = 0; i < w.pin_count; i++) {
        gpio_set_pulls(w.pins[i], !w.pin_high[i], w.pin_high[i]);
    }
    if (w.pin_count > 0) busy_wait_ms(1);
    for (int i = 0; i < w.pin_count; i++) {
        powman_enable_gpio_wakeup(i, w.pins[i], false, w.pin_high[i]);
    }
    if (w.timer_ms >= 0) {
        /* The timer counts whole milliseconds; the alarm must lie ahead. */
        uint64_t ms = static_cast<uint64_t>(std::ceil(w.timer_ms));
        powman_enable_alarm_wakeup_at_ms(powman_timer_get_ms() + (ms > 0 ? ms : 1));
    }
    /* A pin already at its wake level, or an attached debugger, keeps the chip
     * up. The request takes a few power manager clocks to show. */
    busy_wait_ms(1);
    if (powman_hw->current_pwrup_req != 0) {
        powman_disable_all_wakeups();
        return PICO_ERROR_PRECONDITION_NOT_MET;
    }
    powman_power_state awake = POWMAN_POWER_STATE_NONE;
    for (int d = 0; d < POWMAN_POWER_DOMAIN_COUNT; d++) {
        awake = powman_power_state_with_domain_on(awake, static_cast<powman_power_domains>(d));
    }
    powman_power_state asleep = powman_power_state_with_domain_on(POWMAN_POWER_STATE_NONE,
                                                                  POWMAN_POWER_DOMAIN_SRAM_BANK0);
    if (!powman_configure_wakeup_state(asleep, awake)) {
        powman_disable_all_wakeups();
        return PICO_ERROR_INVALID_STATE;
    }
    /* The pad registers lose power with the core, and their reset state is a
     * pull-down that would wake a pin waiting for low at once. Isolation keeps
     * the pad as configured until the next boot sets its function again. */
    for (int i = 0; i < w.pin_count; i++) {
        hw_set_bits(&pads_bank0_hw->io[w.pins[i]], PADS_BANK0_GPIO0_ISO_BITS);
    }
    powman_hw->scratch[0] = kWakeMagic | w.ext1_slots;
    /* Boot normally on wake, not into a saved vector. */
    for (int i = 0; i < 4; i++) powman_hw->boot[i] = 0;

    mik_logfile_close();
#if CYW43_LWIP
    mik__rp2_cyw43_power_off();
#endif
    mik__rp2_usb_detach();
    vTaskDelay(pdMS_TO_TICKS(20)); /* for the host to see the unplug */
    hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);
    vTaskSuspendAll();
    save_and_disable_interrupts();
    scb_hw->scr |= M33_SCR_SLEEPDEEP_BITS;
    if (powman_set_power_state(asleep) == PICO_OK) {
        while (true) __wfi();
    }
    /* A wake raced the power-down, and USB and the radio are already off:
     * start over, as the wake would have. */
    watchdog_reboot(0, 0, 0);
    while (true) tight_loop_contents();
}

void mik__rp2_deep_sleep_us(uint64_t us) {
    MIKRp2Wake w;
    w.timer_ms = static_cast<double>(us) / 1000.0;
    mik__rp2_enter_deep_sleep(w);
}

static JSValue mik__sleep_deep(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRp2Wake w;
    if (!mik__check_sources(ctx, argv[0]) || !mik__read_timer(ctx, argv[0], &w) ||
        !mik__read_ext0(ctx, argv[0], &w) || !mik__read_ext1(ctx, argv[0], &w)) {
        return JS_EXCEPTION;
    }
    int err = mik__rp2_enter_deep_sleep(w);
    return JS_ThrowInternalError(ctx, "deep sleep failed: %s",
                                 err == PICO_ERROR_PRECONDITION_NOT_MET
                                     ? "a wake source is already active (a wake pin at its "
                                       "wake level, or a debugger attached)"
                                     : "the power manager refused the sleep state");
}

/* ── Light sleep ─────────────────────────────────────────────────────── */

static void mik__rp2_alarm_noop(uint alarm) {
    (void)alarm;
}

/* Returns the wake cause. `alarm` is a claimed hardware alarm when the timer
 * is a source, else -1. */
static const char* mik__rp2_enter_light_sleep(const MIKRp2Wake& w, int alarm) {
    mik__rp2_usb_detach();
    vTaskDelay(pdMS_TO_TICKS(20)); /* for the host to see the unplug */
    vTaskSuspendAll();
    uint32_t irqs = save_and_disable_interrupts();
    hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);
    uint32_t systick_csr = systick_hw->csr;
    systick_hw->csr = systick_csr & ~M33_SYST_CSR_ENABLE_BITS;

    /* With interrupts off, any pending interrupt ends WFI, so only the wake
     * sources stay enabled. */
    uint32_t iser[count_of(nvic_hw->iser)];
    for (size_t i = 0; i < count_of(iser); i++) {
        iser[i] = nvic_hw->iser[i];
        nvic_hw->icer[i] = ~0u;
    }
    io_bank0_irq_ctrl_hw_t* irq_ctrl = &io_bank0_hw->proc0_irq_ctrl;
    uint32_t inte[count_of(irq_ctrl->inte)];
    for (size_t i = 0; i < count_of(inte); i++) {
        inte[i] = irq_ctrl->inte[i];
        irq_ctrl->inte[i] = 0;
    }

    /* The crystal drives everything and the PLLs stop, as in MicroPython. */
    clock_stop(clk_usb);
    clock_stop(clk_adc);
    clock_stop(clk_hstx);
    clock_configure(clk_ref, CLOCKS_CLK_REF_CTRL_SRC_VALUE_XOSC_CLKSRC, 0, XOSC_HZ, XOSC_HZ);
    clock_configure(clk_sys, CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLK_REF, 0, XOSC_HZ, XOSC_HZ);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, XOSC_HZ, XOSC_HZ);
    pll_deinit(pll_sys);
    pll_deinit(pll_usb);
    rosc_hw->ctrl = ROSC_CTRL_ENABLE_VALUE_DISABLE << ROSC_CTRL_ENABLE_LSB;

    uint64_t start_us = time_us_64();
    uint64_t target_us = 0;
    bool due = false;
    if (alarm >= 0) {
        target_us = start_us + static_cast<uint64_t>(w.timer_ms * 1000.0);
        due = hardware_alarm_set_target(alarm, from_us_since_boot(target_us));
        irq_set_enabled(TIMER_ALARM_IRQ_NUM(timer_hw, alarm), true);
    }
    uint32_t level = w.gpio_high ? GPIO_IRQ_LEVEL_HIGH : GPIO_IRQ_LEVEL_LOW;
    if (w.gpio >= 0) {
        /* A pin nothing has configured is still isolated and reads low. */
        gpio_set_input_enabled(w.gpio, true);
        hw_clear_bits(&pads_bank0_hw->io[w.gpio], PADS_BANK0_GPIO0_ISO_BITS);
        gpio_set_irq_enabled(w.gpio, level, true);
        irq_set_enabled(IO_IRQ_BANK0, true);
    }
    /* With the timer as the only source, every other clock stops too. A GPIO
     * level needs the IO bank clocked, so then the clocks stay on. */
    uint32_t sleep_en0 = clocks_hw->sleep_en0;
    uint32_t sleep_en1 = clocks_hw->sleep_en1;
    if (w.gpio < 0) {
        clocks_hw->sleep_en0 = CLOCKS_SLEEP_EN0_CLK_REF_POWMAN_BITS |
                               CLOCKS_SLEEP_EN0_CLK_SYS_POWMAN_BITS;
        clocks_hw->sleep_en1 = CLOCKS_SLEEP_EN1_CLK_REF_TICKS_BITS |
                               CLOCKS_SLEEP_EN1_CLK_SYS_TIMER0_BITS;
    }
    scb_hw->scr |= M33_SCR_SLEEPDEEP_BITS;

    const char* cause = nullptr;
    while (!cause) {
        if (alarm >= 0 && !due && (timer_hw->intr & (1u << alarm))) {
            /* The alarm matches the low 32 bits only, so it fires every 2^32 µs
             * until the high word is reached; re-arm until the deadline. */
            timer_hw->intr = 1u << alarm; /* write 1 to clear */
            due = time_us_64() >= target_us ||
                  hardware_alarm_set_target(alarm, from_us_since_boot(target_us));
        }
        if (alarm >= 0 && due) {
            cause = "timer";
        } else if (w.gpio >= 0 && gpio_get(w.gpio) == w.gpio_high) {
            cause = "gpio";
        } else {
            __wfi();
        }
    }

    scb_hw->scr &= ~M33_SCR_SLEEPDEEP_BITS;
    clocks_hw->sleep_en0 = sleep_en0;
    clocks_hw->sleep_en1 = sleep_en1;
    rosc_hw->ctrl = ROSC_CTRL_ENABLE_VALUE_ENABLE << ROSC_CTRL_ENABLE_LSB;
    runtime_init_clocks();
    uint64_t slept_us = time_us_64() - start_us;

    if (alarm >= 0) hardware_alarm_cancel(alarm);
    if (w.gpio >= 0) gpio_set_irq_enabled(w.gpio, level, false);
    for (size_t i = 0; i < count_of(inte); i++) irq_ctrl->inte[i] = inte[i];
    irq_clear(IO_IRQ_BANK0);
    for (size_t i = 0; i < count_of(iser); i++) {
        nvic_hw->icer[i] = ~0u;
        nvic_hw->iser[i] = iser[i];
    }
    systick_hw->csr = systick_csr;
    watchdog_update();
    hw_set_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);
    restore_interrupts(irqs);
    xTaskResumeAll();
    xTaskCatchUpTicks(pdMS_TO_TICKS(slept_us / 1000));
    mik__rp2_usb_attach();
    return cause;
}

static JSValue mik__sleep_light(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRp2Wake w;
    if (!mik__check_sources(ctx, argv[0]) || !mik__read_timer(ctx, argv[0], &w) ||
        !mik__read_light_gpio(ctx, argv[0], &w)) {
        return JS_EXCEPTION;
    }
    if (w.timer_ms < 0 && w.gpio < 0) {
        return JS_ThrowInternalError(ctx, "light sleep failed: %s", "no wakeup source");
    }
    int alarm = -1;
    if (w.timer_ms >= 0) {
        alarm = hardware_alarm_claim_unused(false);
        if (alarm < 0) {
            return JS_ThrowInternalError(ctx, "light sleep failed: %s", "no free timer alarm");
        }
        hardware_alarm_set_callback(alarm, mik__rp2_alarm_noop);
    }
    s_wakeup_cause = mik__rp2_enter_light_sleep(w, alarm);
    mik__gpio_rp2_wake_done();
    if (alarm >= 0) {
        hardware_alarm_set_callback(alarm, nullptr);
        hardware_alarm_unclaim(alarm);
    }
    /* The sleep must not count against the blocking and feed limits. */
    const MIKPlatform* platform = MIK_GetPlatform();
    if (platform->feed_watchdog) platform->feed_watchdog();
    mik__watchdog_wake(MIK_GetRuntime(ctx));
    return JS_UNDEFINED;
}

/* ── Module ──────────────────────────────────────────────────────────── */

static JSValue mik__sleep_get_wakeup_cause(JSContext* ctx, JSValue this_val, int argc,
                                           JSValue* argv) {
    return JS_NewString(ctx, mik__rp2_get_wakeup_cause());
}

static JSValue mik__sleep_can_wake(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    return JS_TRUE;
}

static int mik__sleep_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "deepSleep", JS_NewCFunction(ctx, mik__sleep_deep, "deepSleep", 1));
    JS_SetModuleExport(ctx, m, "lightSleep",
                       JS_NewCFunction(ctx, mik__sleep_light, "lightSleep", 1));
    JS_SetModuleExport(ctx, m, "getWakeupCause",
                       JS_NewCFunction(ctx, mik__sleep_get_wakeup_cause, "getWakeupCause", 0));
    JS_SetModuleExport(ctx, m, "canWakeFromExt0",
                       JS_NewCFunction(ctx, mik__sleep_can_wake, "canWakeFromExt0", 0));
    JS_SetModuleExport(ctx, m, "canWakeFromExt1",
                       JS_NewCFunction(ctx, mik__sleep_can_wake, "canWakeFromExt1", 0));
    return 0;
}

static JSModuleDef* mik__sleep_init(JSContext* ctx) {
    JSModuleDef* m = JS_NewCModule(ctx, "native:mikro/sleep", mik__sleep_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "deepSleep");
    JS_AddModuleExport(ctx, m, "lightSleep");
    JS_AddModuleExport(ctx, m, "getWakeupCause");
    JS_AddModuleExport(ctx, m, "canWakeFromExt0");
    JS_AddModuleExport(ctx, m, "canWakeFromExt1");
    return m;
}

MIK_REGISTER_MODULE(sleep, "native:mikro/sleep", mik__sleep_init, nullptr, nullptr)
