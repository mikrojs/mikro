/**
 * mikro/spi for RP2: the contract of the ESP32 module (mik_spi.cpp in
 * @mikrojs/firmware) on the Pico SDK. `host` is the controller number (0 is
 * spi0, 1 is spi1). RP2 pads have a fixed SPI role, so clk, mosi and miso must
 * belong to that controller. cs is any GPIO pin, driven low around each
 * transfer as the ESP32 driver does, because the hardware CSn pulses between
 * bytes in modes 0 and 2.
 */

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"

#define MIK_SPI_DEFAULT_FREQ 1000000

static JSClassID mik_spi_class_id;

/* Controllers with a live handle. The app restarts in process, so the
 * finalizer clears the entry for the next runtime. */
static bool s_host_active[NUM_SPIS];

typedef struct {
    spi_inst_t* spi;
    int host;
    int clk;
    int mosi;
    int miso;
    int cs;
    bool active;
    bool warned_after_end;
} MIKSPIState;

/* SPI role of GPIO n on its controller (n / 8) % 2, indexed by n % 4. */
enum { MIK_SPI_MISO, MIK_SPI_CS, MIK_SPI_CLK, MIK_SPI_MOSI };
static const char* const s_role_names[] = {"MISO", "CS", "CLK", "MOSI"};

/* ── Helpers ───────────────────────────────────────────────────────── */

static MIKSPIState* mik__spi_get(JSContext* ctx, JSValue this_val) {
    return static_cast<MIKSPIState*>(JS_GetOpaque2(ctx, this_val, mik_spi_class_id));
}

/* Returns the InvalidGpio Result unless `gpio` exists and, when `role` is not
 * -1, has that role on `host`; else JS_UNDEFINED. -1 (not set) passes. */
static JSValue mik__spi_check_gpio(JSContext* ctx, int gpio, int host, int role) {
    const char* chip = MIK_GetPlatform()->get_chip_name();
    if (gpio == -1) return JS_UNDEFINED;
    if (gpio < 0 || gpio >= static_cast<int>(NUM_BANK0_GPIOS))
        return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s", gpio,
                                     chip);
    const int gpio_host = (gpio >> 3) & 1;
    const int gpio_role = gpio & 3;
    if (role != -1 && (gpio_host != host || gpio_role != role))
        return mik__result_err_named(
            ctx, "InvalidGpio", "GPIO %d cannot be %s of SPI host %d on %s; it is %s of host %d",
            gpio, s_role_names[role], host, chip, s_role_names[gpio_role], gpio_host);
    return JS_UNDEFINED;
}

/* Stops the controller, resets its pads and releases its GPIO pins. CS gets a
 * pull-up instead of the reset pull-down, which would select the device. */
static void mik__spi_release(MIKSPIState* s) {
    spi_deinit(s->spi);
    s->spi = nullptr;
    const int gpios[] = {s->clk, s->mosi, s->miso, s->cs};
    for (int gpio : gpios) {
        if (gpio == -1) continue;
        /* Pulls first, so CS is never pulled low in between. */
        gpio_set_pulls(gpio, gpio == s->cs, gpio != s->cs);
        gpio_deinit(gpio);
    }
    s_host_active[s->host] = false;
    MIK_ReleaseGpios(gpios, countof(gpios), "Spi");
    s->active = false;
}

/* True when the handle was ended; the first such call prints a warning. */
static bool mik__spi_ended(MIKSPIState* s, const char* call) {
    if (s->active) return false;
    mik__warn_after_end(&s->warned_after_end, "Spi", s->host, call, "bus");
    return true;
}

static void mik__spi_select(MIKSPIState* s, bool on) {
    if (s->cs != -1) gpio_put(s->cs, !on);
}

/* ── Finalizer ─────────────────────────────────────────────────────── */

static void mik__spi_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKSPIState*>(JS_GetOpaque(val, mik_spi_class_id));
    if (!s) return;
    if (s->active) mik__spi_release(s);
    free(s);
}

static JSClassDef mik_spi_class = {
    .class_name = "Spi",
    .finalizer = mik__spi_finalizer,
};

/* ── Factory ───────────────────────────────────────────────────────── */

/* Spi(host, {clk, mosi, miso?, cs?, freq?, mode?}) → Result<Spi, SpiError> */
static JSValue js_spi(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t host;
    JSValueConst options;
    int32_t clk32, mosi32, miso32 = -1, cs32 = -1, mode = 0;
    double freq = MIK_SPI_DEFAULT_FREQ;
    if (mik__to_int_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, "host", &host) ||
        mik__options_arg(ctx, argc, argv, 1, true, &options) ||
        mik__int_option(ctx, options, "clk", true, &clk32) ||
        mik__int_option(ctx, options, "mosi", true, &mosi32) ||
        mik__int_option(ctx, options, "miso", false, &miso32) ||
        mik__int_option(ctx, options, "cs", false, &cs32) ||
        mik__number_option(ctx, options, "freq", false, &freq) ||
        mik__int_option(ctx, options, "mode", false, &mode))
        return JS_EXCEPTION;
    if (mode < 0 || mode > 3) return JS_ThrowTypeError(ctx, "mode must be 0, 1, 2 or 3");
    int clk = clk32, mosi = mosi32, miso = miso32, cs = cs32;

    const char* chip = MIK_GetPlatform()->get_chip_name();
    const int max_host = NUM_SPIS - 1;
    if (host < 0 || host > max_host)
        return mik__result_err_named(ctx, "InvalidParam", "host must be 0 to %d on %s, got %d",
                                     max_host, chip, (int)host);
    /* The clock divider reaches clk_peri / 65024; faster than clk_peri / 2 runs at that. */
    const uint32_t freq_in = clock_get_hz(clk_peri);
    const uint32_t min_freq = freq_in / (254 * 256) + 1;
    if (!(freq >= min_freq && freq <= INT32_MAX))
        return mik__result_err_named(ctx, "InvalidParam",
                                     "freq must be at least %u Hz on %s, got %g",
                                     (unsigned)min_freq, chip, freq);
    JSValue invalid = mik__spi_check_gpio(ctx, clk, host, MIK_SPI_CLK);
    if (JS_IsUndefined(invalid)) invalid = mik__spi_check_gpio(ctx, mosi, host, MIK_SPI_MOSI);
    if (JS_IsUndefined(invalid)) invalid = mik__spi_check_gpio(ctx, miso, host, MIK_SPI_MISO);
    if (JS_IsUndefined(invalid)) invalid = mik__spi_check_gpio(ctx, cs, host, -1);
    if (!JS_IsUndefined(invalid)) return invalid;
    const int gpios[] = {clk, mosi, miso, cs};
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, countof(gpios), "Spi");
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    if (s_host_active[host]) {
        MIK_ReleaseGpios(gpios, countof(gpios), "Spi");
        return mik__result_err_named(ctx, "BusInitFailed",
                                     "SPI bus init failed: host %d is already in use", (int)host);
    }

    auto* s = static_cast<MIKSPIState*>(calloc(1, sizeof(MIKSPIState)));
    if (!s) {
        MIK_ReleaseGpios(gpios, countof(gpios), "Spi");
        return mik__panic_oom(ctx, "spi state");
    }
    s->spi = SPI_INSTANCE(host);
    s->host = host;
    s->clk = clk;
    s->mosi = mosi;
    s->miso = miso;
    s->cs = cs;
    s->active = true;

    spi_init(s->spi, freq > freq_in / 2 ? freq_in / 2 : static_cast<uint32_t>(freq));
    spi_set_format(s->spi, 8, static_cast<spi_cpol_t>(mode >> 1),
                   static_cast<spi_cpha_t>(mode & 1), SPI_MSB_FIRST);
    gpio_set_function(clk, GPIO_FUNC_SPI);
    gpio_set_function(mosi, GPIO_FUNC_SPI);
    if (miso != -1) gpio_set_function(miso, GPIO_FUNC_SPI);
    if (cs != -1) {
        /* Level before direction, so the device is never selected on creation.
         * No pull-down (the reset default) against the high level. */
        gpio_init(cs);
        gpio_disable_pulls(cs);
        gpio_put(cs, 1);
        gpio_set_dir(cs, GPIO_OUT);
    }
    s_host_active[host] = true;

    JSValue obj = JS_NewObjectClass(ctx, mik_spi_class_id);
    if (JS_IsException(obj)) {
        mik__spi_release(s);
        free(s);
        return obj;
    }
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* ── Methods ───────────────────────────────────────────────────────── */

/* end() — stops the controller; calling it again does nothing */
static JSValue js_spi_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__spi_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (s->active) mik__spi_release(s);
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

static JSValue js_spi_transfer(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__spi_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    size_t data_len;
    uint8_t* data = mik__bytes_arg(ctx, argv[0], "data", &data_len);
    if (!data) return JS_EXCEPTION;
    if (mik__spi_ended(s, "transfer()"))
        return mik__result_ok(ctx, JS_NewUint8ArrayCopy(ctx, nullptr, 0));

    /* Allocate receive buffer with js_malloc (MIK_NewUint8Array takes ownership) */
    auto* rx_buf = static_cast<uint8_t*>(js_malloc(ctx, data_len ? data_len : 1));
    if (!rx_buf) return JS_EXCEPTION;

    /* The master drives the clock, so a transfer cannot stall. */
    mik__spi_select(s, true);
    spi_write_read_blocking(s->spi, data, rx_buf, data_len);
    mik__spi_select(s, false);

    JSValue result = MIK_NewUint8Array(ctx, rx_buf, data_len);
    return mik__result_ok(ctx, result);
}

static JSValue js_spi_write(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__spi_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    size_t data_len;
    uint8_t* data = mik__bytes_arg(ctx, argv[0], "data", &data_len);
    if (!data) return JS_EXCEPTION;
    if (mik__spi_ended(s, "write()")) return mik__result_ok_void(ctx);

    /* Returns once the last bit has left the shift register. */
    mik__spi_select(s, true);
    spi_write_blocking(s->spi, data, data_len);
    mik__spi_select(s, false);

    return mik__result_ok_void(ctx);
}

/* ── Prototype ─────────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik_spi_proto_funcs[] = {
    MIK_CFUNC_DEF("end", 0, js_spi_end),
    MIK_CFUNC_DEF("transfer", 1, js_spi_transfer),
    MIK_CFUNC_DEF("write", 1, js_spi_write),
};

/* ── Module init ───────────────────────────────────────────────────── */

static int mik__spi_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "Spi", JS_NewCFunction(ctx, js_spi, "Spi", 2));
    return 0;
}

static JSModuleDef* mik__spi_init(JSContext* ctx) {
    JSRuntime* rt = JS_GetRuntime(ctx);

    /* Register class (once per runtime) */
    MIK_NewClassID(rt, &mik_spi_class_id);
    JS_NewClass(rt, mik_spi_class_id, &mik_spi_class);

    /* Create prototype with methods */
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik_spi_proto_funcs, countof(mik_spi_proto_funcs));
    JS_SetClassProto(ctx, mik_spi_class_id, proto); /* consumed */

    /* Register module */
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/spi", mik__spi_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "Spi");
    return m;
}

MIK__REGISTER_PUBLIC_MODULE(spi, "mikro/spi", mik__spi_init, nullptr, nullptr)
