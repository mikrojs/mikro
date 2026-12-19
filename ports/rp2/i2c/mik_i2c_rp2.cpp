/**
 * mikro/i2c for RP2: the contract of the ESP32 module (mik_i2c.cpp in
 * @mikrojs/firmware) on the Pico SDK. `bus` is the controller number (0 is
 * i2c0, 1 is i2c1). RP2 pads have a fixed I2C role, so sda and scl must belong
 * to that controller. Transfers block the JS task, bounded by the timeout.
 */

#include <cmath>
#include <cstring>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"

#define MIK_I2C_DEFAULT_FREQ 100000
#define MIK_I2C_MAX_FREQ 1000000
#define MIK_I2C_DEFAULT_TIMEOUT_MS 100
#define MIK_I2C_SCAN_START 0x08
#define MIK_I2C_SCAN_END 0x77
#define MIK_I2C_MAX_PENDING_WRITE 256
#define MIK_I2C_MAX_READ 65535

static JSClassID mik_i2c_class_id;

/* Controllers with a live handle. The app restarts in process, so the
 * finalizer clears the entry for the next runtime. */
static bool s_bus_active[NUM_I2CS];

typedef struct {
    i2c_inst_t* i2c;
    int port;
    int sda;
    int scl;
    uint32_t freq;
    uint32_t timeout_ms;
    bool active;
    bool warned_after_end;
    /* Pending write buffer for stop=false (sent with a repeated start by read) */
    uint8_t pending_write[MIK_I2C_MAX_PENDING_WRITE];
    size_t pending_write_len;
    uint16_t pending_write_addr;
    bool has_pending_write;
} MIKI2CState;

/* ── Helpers ───────────────────────────────────────────────────────── */

static MIKI2CState* mik__i2c_get(JSContext* ctx, JSValue this_val) {
    auto* s = static_cast<MIKI2CState*>(JS_GetOpaque2(ctx, this_val, mik_i2c_class_id));
    return s;
}

static void mik__i2c_clear_pending(MIKI2CState* s) {
    s->has_pending_write = false;
    s->pending_write_len = 0;
}

/* GPIO n is SDA (n even) or SCL (n odd) of controller (n / 2) % 2. Returns the
 * InvalidGpio Result unless `gpio` exists and has that role, else JS_UNDEFINED. */
static JSValue mik__i2c_check_gpio(JSContext* ctx, int gpio, int port, bool is_sda) {
    const char* chip = MIK_GetPlatform()->get_chip_name();
    if (gpio < 0 || gpio >= static_cast<int>(NUM_BANK0_GPIOS))
        return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s", gpio,
                                     chip);
    const int gpio_port = (gpio >> 1) & 1;
    const bool gpio_sda = (gpio & 1) == 0;
    if (gpio_port != port || gpio_sda != is_sda)
        return mik__result_err_named(ctx, "InvalidGpio",
                                     "GPIO %d cannot be %s of I2C bus %d on %s; it is %s of bus %d",
                                     gpio, is_sda ? "SDA" : "SCL", port, chip,
                                     gpio_sda ? "SDA" : "SCL", gpio_port);
    return JS_UNDEFINED;
}

/* Gives a pad back as it was at reset: no function, pull-down on. */
static void mik__i2c_pad_reset(int gpio) {
    gpio_deinit(gpio);
    gpio_set_pulls(gpio, false, true);
}

/* Stops the controller, resets its pads and releases its GPIO pins. */
static void mik__i2c_release(MIKI2CState* s) {
    mik__i2c_clear_pending(s);
    i2c_deinit(s->i2c);
    s->i2c = nullptr;
    mik__i2c_pad_reset(s->sda);
    mik__i2c_pad_reset(s->scl);
    s_bus_active[s->port] = false;
    const int gpios[] = {s->sda, s->scl};
    MIK_ReleaseGpios(gpios, countof(gpios), "I2c");
    s->active = false;
}

/* True when the handle was ended; the first such call prints a warning. */
static bool mik__i2c_ended(MIKI2CState* s, const char* call) {
    if (s->active) return false;
    mik__warn_after_end(&s->warned_after_end, "I2c", s->port, call, "bus");
    return true;
}

/* JS_UNDEFINED for a 7-bit address, else the InvalidParam Result. */
static JSValue mik__i2c_check_address(JSContext* ctx, double addr) {
    if (addr >= 0 && addr <= 0x7f && std::trunc(addr) == addr) return JS_UNDEFINED;
    return mik__result_err_named(ctx, "InvalidParam",
                                 "address must be an integer from 0 to 0x7f, got %g", addr);
}

/* Describes a failed transfer: a timeout, else a NACK (the SDK returns the
 * bytes sent when a data byte is not acknowledged). The SDK abandons a
 * timed-out transfer half way, so the controller is reset before the next one. */
static const char* mik__i2c_failure(MIKI2CState* s, int rc) {
    if (rc != PICO_ERROR_TIMEOUT) {
        /* The controller sent a STOP; a failed stop=false write must not ReSTART next. */
        s->i2c->restart_on_next = false;
        return "no acknowledge";
    }
    i2c_init(s->i2c, s->freq);
    return "timeout";
}

/* ── Finalizer ─────────────────────────────────────────────────────── */

static void mik__i2c_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKI2CState*>(JS_GetOpaque(val, mik_i2c_class_id));
    if (!s) return;
    if (s->active) mik__i2c_release(s);
    free(s);
}

static JSClassDef mik_i2c_class = {
    .class_name = "I2c",
    .finalizer = mik__i2c_finalizer,
};

/* ── Factory ───────────────────────────────────────────────────────── */

/* I2c(bus, {sda, scl, freq?, timeout?}) → Result<I2c, I2cError> */
static JSValue js_i2c(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t port;
    JSValueConst options;
    int32_t sda32, scl32;
    double freq = MIK_I2C_DEFAULT_FREQ;
    double timeout = MIK_I2C_DEFAULT_TIMEOUT_MS;
    if (mik__to_int_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, "bus", &port) ||
        mik__options_arg(ctx, argc, argv, 1, true, &options) ||
        mik__int_option(ctx, options, "sda", true, &sda32) ||
        mik__int_option(ctx, options, "scl", true, &scl32) ||
        mik__number_option(ctx, options, "freq", false, &freq) ||
        mik__number_option(ctx, options, "timeout", false, &timeout))
        return JS_EXCEPTION;
    int sda = sda32, scl = scl32;

    const char* chip = MIK_GetPlatform()->get_chip_name();
    const int max_bus = NUM_I2CS - 1;
    if (port < 0 || port > max_bus)
        return mik__result_err_named(ctx, "InvalidParam", "bus must be 0 to %d on %s, got %d",
                                     max_bus, chip, (int)port);
    /* The SCL divider counts clk_sys cycles in 16 bits; the controller tops out
     * at fast mode plus. */
    const uint32_t min_freq = clock_get_hz(clk_sys) / 100000;
    if (!(freq >= min_freq && freq <= MIK_I2C_MAX_FREQ))
        return mik__result_err_named(ctx, "InvalidParam", "freq must be %u to %d Hz on %s, got %g",
                                     (unsigned)min_freq, MIK_I2C_MAX_FREQ, chip, freq);
    if (!(timeout >= 0 && timeout <= INT32_MAX))
        return mik__result_err_named(ctx, "InvalidParam", "timeout must be 0 ms or more, got %g",
                                     timeout);
    JSValue invalid = mik__i2c_check_gpio(ctx, sda, port, true);
    if (JS_IsUndefined(invalid)) invalid = mik__i2c_check_gpio(ctx, scl, port, false);
    if (!JS_IsUndefined(invalid)) return invalid;
    const int gpios[] = {sda, scl};
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, countof(gpios), "I2c");
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    if (s_bus_active[port]) {
        MIK_ReleaseGpios(gpios, countof(gpios), "I2c");
        return mik__result_err_named(ctx, "BusInitFailed",
                                     "failed to initialize I2C bus %d: already in use",
                                     (int)port);
    }

    auto* s = static_cast<MIKI2CState*>(calloc(1, sizeof(MIKI2CState)));
    if (!s) {
        MIK_ReleaseGpios(gpios, countof(gpios), "I2c");
        return mik__panic_oom(ctx, "i2c state");
    }
    s->i2c = I2C_INSTANCE(port);
    s->port = port;
    s->sda = sda;
    s->scl = scl;
    s->freq = static_cast<uint32_t>(freq);
    s->timeout_ms = static_cast<uint32_t>(timeout);
    s->active = true;

    i2c_init(s->i2c, s->freq);
    gpio_set_function(sda, GPIO_FUNC_I2C);
    gpio_set_function(scl, GPIO_FUNC_I2C);
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    s_bus_active[port] = true;

    JSValue obj = JS_NewObjectClass(ctx, mik_i2c_class_id);
    if (JS_IsException(obj)) {
        mik__i2c_release(s);
        free(s);
        return obj;
    }
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* ── Methods ───────────────────────────────────────────────────────── */

/* end() — stops the controller; calling it again does nothing */
static JSValue js_i2c_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2c_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (s->active) mik__i2c_release(s);
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

static JSValue js_i2c_write(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2c_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;

    double addr_num;
    if (mik__to_number_arg(ctx, argv[0], "address", &addr_num)) return JS_EXCEPTION;
    size_t data_len;
    uint8_t* data = mik__bytes_arg(ctx, argv[1], "data", &data_len);
    if (!data) return JS_EXCEPTION;
    /* Check stop parameter (default: true) */
    bool stop = true;
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsBool(argv[2])) return JS_ThrowTypeError(ctx, "stop must be a boolean");
        stop = JS_ToBool(ctx, argv[2]);
    }
    if (mik__i2c_ended(s, "write()")) return mik__result_ok_void(ctx);
    JSValue invalid = mik__i2c_check_address(ctx, addr_num);
    if (!JS_IsUndefined(invalid)) return invalid;
    auto addr = static_cast<uint16_t>(addr_num);

    if (!stop) {
        /* Buffer write data for the read that follows */
        if (data_len > MIK_I2C_MAX_PENDING_WRITE)
            return mik__result_err_tag(ctx, "WriteTooLarge");
        memcpy(s->pending_write, data, data_len);
        s->pending_write_len = data_len;
        s->pending_write_addr = addr;
        s->has_pending_write = true;
        return mik__result_ok_void(ctx);
    }

    /* Normal write with STOP */
    mik__i2c_clear_pending(s);

    /* The controller cannot send an address with no data bytes. */
    if (data_len == 0)
        return mik__result_err_named(ctx, "WriteFailed",
                                     "I2C write to 0x%02x failed: no data to write", addr);
    int rc = i2c_write_blocking_until(s->i2c, addr, data, data_len, false,
                                      make_timeout_time_ms(s->timeout_ms));
    if (rc != static_cast<int>(data_len))
        return mik__result_err_named(ctx, "WriteFailed", "I2C write to 0x%02x failed: %s", addr,
                                     mik__i2c_failure(s, rc));

    return mik__result_ok_void(ctx);
}

static JSValue js_i2c_read(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2c_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;

    double addr_num;
    double length;
    if (mik__to_number_arg(ctx, argv[0], "address", &addr_num) ||
        mik__to_number_arg(ctx, argv[1], "bytes", &length))
        return JS_EXCEPTION;
    if (mik__i2c_ended(s, "read()"))
        return mik__result_ok(ctx, JS_NewUint8ArrayCopy(ctx, nullptr, 0));
    JSValue invalid = mik__i2c_check_address(ctx, addr_num);
    if (!JS_IsUndefined(invalid)) return invalid;
    auto addr = static_cast<uint16_t>(addr_num);
    if (!(length >= 1 && length <= MIK_I2C_MAX_READ && std::trunc(length) == length))
        return mik__result_err_named(ctx, "InvalidParam",
                                     "bytes must be an integer from 1 to %d, got %g",
                                     MIK_I2C_MAX_READ, length);
    auto bytes = static_cast<size_t>(length);

    /* Allocate with js_malloc — MIK_NewUint8Array takes ownership and frees via js_free_rt */
    auto* buf = static_cast<uint8_t*>(js_malloc(ctx, bytes));
    if (!buf) return JS_EXCEPTION;

    /* One timeout covers the whole operation, as on ESP32. */
    absolute_time_t until = make_timeout_time_ms(s->timeout_ms);
    int rc = 0;
    size_t sent = 0;
    if (s->has_pending_write && s->pending_write_addr == addr && s->pending_write_len > 0) {
        /* Combined write-read (ReSTART): the write holds the bus for the read */
        sent = s->pending_write_len;
        rc = i2c_write_blocking_until(s->i2c, addr, s->pending_write, sent, true, until);
    }
    mik__i2c_clear_pending(s);
    if (rc == static_cast<int>(sent))
        rc = i2c_read_blocking_until(s->i2c, addr, buf, bytes, false, until);
    else if (rc >= 0)
        rc = PICO_ERROR_GENERIC; /* a data byte of the write was not acknowledged */

    if (rc < 0) {
        js_free(ctx, buf);
        return mik__result_err_named(ctx, "ReadFailed", "I2C read from 0x%02x failed: %s", addr,
                                     mik__i2c_failure(s, rc));
    }

    /* MIK_NewUint8Array takes ownership of buf — do NOT free it */
    return mik__result_ok(ctx, MIK_NewUint8Array(ctx, buf, bytes));
}

static JSValue js_i2c_scan(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2c_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (mik__i2c_ended(s, "scan()"))
        return mik__result_ok(ctx, JS_NewUint8ArrayCopy(ctx, nullptr, 0));
    mik__i2c_clear_pending(s);

    /* Worst case: all addresses respond */
    uint8_t found[MIK_I2C_SCAN_END - MIK_I2C_SCAN_START + 1];
    int count = 0;

    for (int addr = MIK_I2C_SCAN_START; addr <= MIK_I2C_SCAN_END; addr++) {
        /* The controller cannot send a bare address, so the probe reads one byte. */
        uint8_t byte;
        int rc = i2c_read_blocking_until(s->i2c, static_cast<uint8_t>(addr), &byte, 1, false,
                                         make_timeout_time_ms(s->timeout_ms));
        if (rc >= 0) {
            found[count++] = static_cast<uint8_t>(addr);
        } else if (rc == PICO_ERROR_TIMEOUT) {
            /* A line is held low. Every other address would time out too. */
            return mik__result_err_named(ctx, "ReadFailed", "I2C scan failed at 0x%02x: %s", addr,
                                         mik__i2c_failure(s, rc));
        }
    }

    size_t alloc_size = count > 0 ? count : 1;
    auto* result = static_cast<uint8_t*>(js_malloc(ctx, alloc_size));
    if (!result) return JS_EXCEPTION;
    if (count > 0) memcpy(result, found, count);

    /* MIK_NewUint8Array takes ownership of result — do NOT free it */
    return mik__result_ok(ctx, MIK_NewUint8Array(ctx, result, count));
}

/* ── Prototype ─────────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik_i2c_proto_funcs[] = {
    MIK_CFUNC_DEF("end", 0, js_i2c_end),
    MIK_CFUNC_DEF("write", 3, js_i2c_write),
    MIK_CFUNC_DEF("read", 2, js_i2c_read),
    MIK_CFUNC_DEF("scan", 0, js_i2c_scan),
};

/* ── Module init ───────────────────────────────────────────────────── */

static int mik__i2c_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "I2c", JS_NewCFunction(ctx, js_i2c, "I2c", 2));
    return 0;
}

static JSModuleDef* mik__i2c_init(JSContext* ctx) {
    JSRuntime* rt = JS_GetRuntime(ctx);

    /* Register class (once per runtime) */
    MIK_NewClassID(rt, &mik_i2c_class_id);
    JS_NewClass(rt, mik_i2c_class_id, &mik_i2c_class);

    /* Create prototype with methods */
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik_i2c_proto_funcs, countof(mik_i2c_proto_funcs));
    JS_SetClassProto(ctx, mik_i2c_class_id, proto); /* consumed */

    /* Register module */
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/i2c", mik__i2c_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "I2c");
    return m;
}

MIK__REGISTER_PUBLIC_MODULE(i2c, "mikro/i2c", mik__i2c_init, nullptr, nullptr)
