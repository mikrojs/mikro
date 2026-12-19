/**
 * mikro/neopixel for RP2: the contract of the ESP32 module (mik_neopixel.cpp
 * in @mikrojs/firmware) on the Pico SDK. Each strip gets its own PIO state
 * machine and copy of the WS2812 program (ws2812.pio), claimed from any PIO
 * block with one free, and a DMA channel that feeds it the pixel bytes, so a
 * task switch during show() cannot stall the strip into an early latch.
 * show() blocks until the strip has latched the data.
 */

#include <cstring>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "pico/time.h"
#include "ws2812.pio.h"

#define MIK_NEOPIXEL_BIT_HZ 800000
#define MIK_NEOPIXEL_MAX_LEDS 1024
/* Low time that makes the strip latch, the same as the ESP32 module sends. */
#define MIK_NEOPIXEL_RESET_US 50

static JSClassID mik_neopixel_class_id;

/* ── Per-instance state ────────────────────────────────────────────── */

typedef struct {
    int gpio;
    int num_leds;
    int bytes_per_led;  // 3 for RGB (GRB wire order), 4 for RGBW (GRBW)
    PIO pio;
    uint sm;
    uint offset;         // of the program in the PIO's instruction memory
    uint dma;
    uint8_t* pixel_buf;  // GRB(W) encoded, num_leds * bytes_per_led
    bool active;
    bool warned_after_end;
} MIKNeoPixelState;

/* ── Helpers ───────────────────────────────────────────────────────── */

static MIKNeoPixelState* mik__neopixel_get(JSContext* ctx, JSValue this_val) {
    return static_cast<MIKNeoPixelState*>(JS_GetOpaque2(ctx, this_val, mik_neopixel_class_id));
}

/* Starts the state machine: autopull one byte, MSB first. DMA writes bytes to
 * the FIFO, and a narrow write fills every byte lane, so the top byte of each
 * FIFO word is the one written. */
static void mik__neopixel_sm_init(MIKNeoPixelState* s) {
    pio_gpio_init(s->pio, s->gpio);
    pio_sm_set_consecutive_pindirs(s->pio, s->sm, s->gpio, 1, true);
    pio_sm_config c = mik_ws2812_program_get_default_config(s->offset);
    sm_config_set_sideset_pins(&c, s->gpio);
    sm_config_set_out_shift(&c, false, true, 8);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    const int cycles_per_bit = mik_ws2812_T1 + mik_ws2812_T2 + mik_ws2812_T3;
    sm_config_set_clkdiv(&c, static_cast<float>(clock_get_hz(clk_sys)) /
                                 (MIK_NEOPIXEL_BIT_HZ * cycles_per_bit));
    pio_sm_init(s->pio, s->sm, s->offset, &c);
    pio_sm_set_enabled(s->pio, s->sm, true);
}

/* Releases the state machine, program, pixel buffer and GPIO claim. The
 * app restarts in process, so the pad goes back to its reset state too. */
static void mik__neopixel_release(MIKNeoPixelState* s) {
    pio_sm_set_enabled(s->pio, s->sm, false);
    pio_sm_set_consecutive_pindirs(s->pio, s->sm, s->gpio, 1, false);
    pio_remove_program_and_unclaim_sm(&mik_ws2812_program, s->pio, s->sm, s->offset);
    dma_channel_unclaim(s->dma);
    gpio_deinit(s->gpio);
    gpio_set_pulls(s->gpio, false, true);
    free(s->pixel_buf);
    s->pixel_buf = nullptr;
    MIK_ReleaseGpio(s->gpio, "NeoPixel");
    s->active = false;
}

/* True when the handle was ended; the first such call prints a warning. */
static bool mik__neopixel_ended(MIKNeoPixelState* s, const char* call) {
    if (s->active) return false;
    mik__warn_after_end(&s->warned_after_end, "NeoPixel", s->gpio, call, "pin");
    return true;
}

/* ── Finalizer ─────────────────────────────────────────────────────── */

static void mik__neopixel_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKNeoPixelState*>(JS_GetOpaque(val, mik_neopixel_class_id));
    if (!s) return;
    if (s->active) mik__neopixel_release(s);
    free(s);
}

static JSClassDef mik_neopixel_class = {
    .class_name = "NeoPixel",
    .finalizer = mik__neopixel_finalizer,
};

/* ── Factory ───────────────────────────────────────────────────────── */

/* NeoPixel(gpio, {count, rgbw?}) → Result<NeoPixel, NeoPixelError> */
static JSValue js_neopixel(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t gpio;
    JSValueConst options;
    int32_t num_leds;
    bool rgbw = false;
    if (mik__to_int_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, "gpio", &gpio) ||
        mik__options_arg(ctx, argc, argv, 1, true, &options) ||
        mik__int_option(ctx, options, "count", true, &num_leds) ||
        mik__bool_option(ctx, options, "rgbw", &rgbw))
        return JS_EXCEPTION;

    if (num_leds <= 0 || num_leds > MIK_NEOPIXEL_MAX_LEDS)
        return mik__result_err_named(ctx, "InvalidParam", "count must be 1 to %d, got %d",
                                     MIK_NEOPIXEL_MAX_LEDS, num_leds);
    if (gpio < 0 || gpio >= static_cast<int>(NUM_BANK0_GPIOS))
        return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s", gpio,
                                     MIK_GetPlatform()->get_chip_name());
    const int gpios[] = {gpio};
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, 1, "NeoPixel");
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    int bytes_per_led = rgbw ? 4 : 3;
    size_t buf_size = static_cast<size_t>(num_leds) * bytes_per_led;
    auto* pixel_buf = static_cast<uint8_t*>(calloc(1, buf_size));
    auto* s = static_cast<MIKNeoPixelState*>(calloc(1, sizeof(MIKNeoPixelState)));
    if (!pixel_buf || !s) {
        free(pixel_buf);
        free(s);
        MIK_ReleaseGpio(gpio, "NeoPixel");
        return mik__panic_oom(ctx, "neopixel buffers");
    }

    /* Any PIO block that can reach the GPIO pin; the wireless driver may hold one. */
    if (!pio_claim_free_sm_and_add_program_for_gpio_range(&mik_ws2812_program, &s->pio, &s->sm,
                                                          &s->offset, gpio, 1, true)) {
        free(pixel_buf);
        free(s);
        MIK_ReleaseGpio(gpio, "NeoPixel");
        return mik__result_err_named(ctx, "ConfigFailed",
                                     "no free PIO state machine or program space for GPIO %d",
                                     gpio);
    }
    int dma = dma_claim_unused_channel(false);
    if (dma < 0) {
        pio_remove_program_and_unclaim_sm(&mik_ws2812_program, s->pio, s->sm, s->offset);
        free(pixel_buf);
        free(s);
        MIK_ReleaseGpio(gpio, "NeoPixel");
        return mik__result_err_named(ctx, "ConfigFailed", "no free DMA channel for GPIO %d",
                                     gpio);
    }
    s->dma = static_cast<uint>(dma);

    s->gpio = gpio;
    s->num_leds = num_leds;
    s->bytes_per_led = bytes_per_led;
    s->pixel_buf = pixel_buf;
    s->active = true;
    mik__neopixel_sm_init(s);

    JSValue obj = JS_NewObjectClass(ctx, mik_neopixel_class_id);
    if (JS_IsException(obj)) {
        mik__neopixel_release(s);
        free(s);
        return obj;
    }
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* ── Methods ───────────────────────────────────────────────────────── */

/* setPixel(index, r, g, b [, w]) */
static JSValue js_neopixel_set_pixel(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__neopixel_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;

    /* Convert every argument before the ended check: a valueOf can call end(). */
    int32_t index, r, g, b;
    int32_t w = 0;
    if (JS_ToInt32(ctx, &index, argv[0])) return JS_EXCEPTION;
    if (JS_ToInt32(ctx, &r, argv[1])) return JS_EXCEPTION;
    if (JS_ToInt32(ctx, &g, argv[2])) return JS_EXCEPTION;
    if (JS_ToInt32(ctx, &b, argv[3])) return JS_EXCEPTION;
    if (s->bytes_per_led == 4 && argc >= 5) {
        if (JS_ToInt32(ctx, &w, argv[4])) return JS_EXCEPTION;
    }

    if (mik__neopixel_ended(s, "setPixel()")) return mik__result_ok_void(ctx);
    if (index < 0 || index >= s->num_leds) return mik__result_err_tag(ctx, "IndexOutOfRange");

    uint8_t* p = s->pixel_buf + index * s->bytes_per_led;
    // WS2812 wire order: GRB
    p[0] = static_cast<uint8_t>(g & 0xFF);
    p[1] = static_cast<uint8_t>(r & 0xFF);
    p[2] = static_cast<uint8_t>(b & 0xFF);
    if (s->bytes_per_led == 4) {
        p[3] = static_cast<uint8_t>(w & 0xFF);
    }

    return mik__result_ok_void(ctx);
}

/* fill(r, g, b [, w]) */
static JSValue js_neopixel_fill(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__neopixel_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;

    /* Convert every argument before the ended check: a valueOf can call end(). */
    int32_t r, g, b;
    if (JS_ToInt32(ctx, &r, argv[0])) return JS_EXCEPTION;
    if (JS_ToInt32(ctx, &g, argv[1])) return JS_EXCEPTION;
    if (JS_ToInt32(ctx, &b, argv[2])) return JS_EXCEPTION;

    int32_t w = 0;
    if (s->bytes_per_led == 4 && argc >= 4) {
        if (JS_ToInt32(ctx, &w, argv[3])) return JS_EXCEPTION;
    }

    if (mik__neopixel_ended(s, "fill()")) return mik__result_ok_void(ctx);

    for (int i = 0; i < s->num_leds; i++) {
        uint8_t* p = s->pixel_buf + i * s->bytes_per_led;
        p[0] = static_cast<uint8_t>(g & 0xFF);
        p[1] = static_cast<uint8_t>(r & 0xFF);
        p[2] = static_cast<uint8_t>(b & 0xFF);
        if (s->bytes_per_led == 4) {
            p[3] = static_cast<uint8_t>(w & 0xFF);
        }
    }

    return mik__result_ok_void(ctx);
}

/* Transmits the pixel buffer and waits for it to go out. Interrupts stay on:
 * DMA keeps the FIFO full, and the state machine keeps the bit timing. */
static JSValue mik__neopixel_transmit(JSContext* ctx, MIKNeoPixelState* s) {
    dma_channel_config c = dma_channel_get_default_config(s->dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(s->pio, s->sm, true));
    dma_channel_configure(s->dma, &c, &s->pio->txf[s->sm], s->pixel_buf,
                          static_cast<uint>(s->num_leds * s->bytes_per_led), true);
    dma_channel_wait_for_finish_blocking(s->dma);
    /* An empty FIFO means the last byte is shifting out; wait for it, then the latch. */
    while (!pio_sm_is_tx_fifo_empty(s->pio, s->sm)) tight_loop_contents();
    busy_wait_us(8 * 1000000 / MIK_NEOPIXEL_BIT_HZ + 1 + MIK_NEOPIXEL_RESET_US);
    return mik__result_ok_void(ctx);
}

/* show() — transmit pixel buffer via PIO */
static JSValue js_neopixel_show(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__neopixel_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (mik__neopixel_ended(s, "show()")) return mik__result_ok_void(ctx);
    return mik__neopixel_transmit(ctx, s);
}

/* clear() — zero all pixels and transmit */
static JSValue js_neopixel_clear(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__neopixel_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (mik__neopixel_ended(s, "clear()")) return mik__result_ok_void(ctx);
    memset(s->pixel_buf, 0, static_cast<size_t>(s->num_leds) * s->bytes_per_led);
    return mik__neopixel_transmit(ctx, s);
}

/* end() — release PIO resources; calling it again does nothing */
static JSValue js_neopixel_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__neopixel_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (s->active) mik__neopixel_release(s);
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

/* ── Prototype ─────────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik_neopixel_proto_funcs[] = {
    MIK_CFUNC_DEF("setPixel", 5, js_neopixel_set_pixel),
    MIK_CFUNC_DEF("fill", 4, js_neopixel_fill),
    MIK_CFUNC_DEF("show", 0, js_neopixel_show),
    MIK_CFUNC_DEF("clear", 0, js_neopixel_clear),
    MIK_CFUNC_DEF("end", 0, js_neopixel_end),
};

/* ── Module init ───────────────────────────────────────────────────── */

static int mik__neopixel_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "NeoPixel", JS_NewCFunction(ctx, js_neopixel, "NeoPixel", 2));
    return 0;
}

static JSModuleDef* mik__neopixel_init(JSContext* ctx) {
    JSRuntime* rt = JS_GetRuntime(ctx);

    /* Register class (once per runtime) */
    MIK_NewClassID(rt, &mik_neopixel_class_id);
    JS_NewClass(rt, mik_neopixel_class_id, &mik_neopixel_class);

    /* Create prototype with methods */
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik_neopixel_proto_funcs,
                               countof(mik_neopixel_proto_funcs));
    JS_SetClassProto(ctx, mik_neopixel_class_id, proto); /* consumed */

    /* Register module */
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/neopixel", mik__neopixel_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "NeoPixel");
    return m;
}

MIK__REGISTER_PUBLIC_MODULE(neopixel, "mikro/neopixel", mik__neopixel_init, nullptr, nullptr)
