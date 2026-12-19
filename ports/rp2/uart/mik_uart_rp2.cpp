/**
 * mikro/uart for RP2: the contract of the ESP32 module (mik_uart.cpp in
 * @mikrojs/firmware) on the Pico SDK. RP2 pads have a fixed UART role, so tx
 * and rx must belong to the requested port. The RX interrupt copies the FIFO
 * into a ring buffer; the loop consumer hands it to a pending read. Writes
 * block until the data is in the TX FIFO, like the ESP driver without a TX
 * buffer.
 */

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"

#define MIK_UART_RX_BUF_SIZE 2048
#define MIK_UART_PORTS static_cast<int>(NUM_UARTS)
#define MIK_UART_MAX_INSTANCES MIK_UART_PORTS

/* The SDK's stdio UART carries printf and panic output, so apps cannot have it. */
#if LIB_PICO_STDIO_UART && defined(PICO_DEFAULT_UART)
#define MIK__UART_CONSOLE_PORT PICO_DEFAULT_UART
#else
#define MIK__UART_CONSOLE_PORT -1
#endif

static_assert((MIK_UART_RX_BUF_SIZE & (MIK_UART_RX_BUF_SIZE - 1)) == 0,
              "MIK_UART_RX_BUF_SIZE must be a power of two");

static JSClassID mik_uart_class_id;
static int mik__uart_slot = -1;

/* Forward decl: defined alongside the iterator class further down. The Uart
 * state holds a non-owning backpointer so end() can mark the active iterator
 * as exhausted without having to reach through JS. */
struct MIKUartIterState;
static void mik__uart_iter_detach(MIKUartIterState* it);

/* ── State ────────────────────────────────────────────────────────── */

struct MIKUartState {
    uart_inst_t* uart;
    int port;
    int tx_pin;  // -1 if RX-only
    int rx_pin;  // -1 if TX-only
    bool active;
    bool warned_after_end;
    bool reading;             // active read() iterator exists
    MIKPromise read_promise;  // pending next() promise (when waiting for data)
    /* Non-owning ref to the active iterator (when reading == true). The iter
     * holds a strong ref to this Uart via uart_jsval, so this back-edge is
     * always cleared (iter_return / finalizer) before the Uart can outlive
     * the iterator. */
    MIKUartIterState* iter;
};

/* Received bytes of one port, filled by the interrupt and drained by the JS
 * task. Indices run freely; head - tail is the count. */
struct MIKUartRx {
    uint8_t* buf;  // nullptr unless the port has an RX pin
    std::atomic<uint32_t> head;
    std::atomic<uint32_t> tail;
};

/* Per port, across runtimes: the app restarts in process, so release() clears
 * these for the next runtime. */
static MIKUartRx s_rx[MIK_UART_PORTS];
static bool s_port_active[MIK_UART_PORTS];

/* Per-runtime tracking of all Uart instances for the loop consumer */
struct MIKUartSlot {
    MIKUartState* instances[MIK_UART_MAX_INSTANCES];
    int count;
};

static inline MIKUartSlot*& mik__uart_slot_data(MIKRuntime* rt) {
    return reinterpret_cast<MIKUartSlot*&>(rt->module_data[mik__uart_slot]);
}

static void mik__uart_track(MIKRuntime* mik_rt, MIKUartState* s) {
    auto* slot = mik__uart_slot_data(mik_rt);
    if (!slot) return;
    if (slot->count >= MIK_UART_MAX_INSTANCES) return;
    slot->instances[slot->count++] = s;
}

static void mik__uart_untrack(MIKRuntime* mik_rt, MIKUartState* s) {
    auto* slot = mik_rt ? mik__uart_slot_data(mik_rt) : nullptr;
    if (!slot) return;
    for (int i = 0; i < slot->count; i++) {
        if (slot->instances[i] == s) {
            slot->instances[i] = slot->instances[--slot->count];
            return;
        }
    }
}

/* ── Interrupt ────────────────────────────────────────────────────── */

/* Shared by both UART lines. Runs in interrupt context: no QuickJS, no
 * FreeRTOS calls. Draining the FIFO clears the RX and RX-timeout interrupts;
 * with the buffer full the byte is dropped, as the ESP driver drops it. Bytes
 * past the 32-byte FIFO while flash writes hold interrupts off are lost too. */
static void mik__uart_irq(void) {
    for (int i = 0; i < MIK_UART_PORTS; i++) {
        MIKUartRx* rx = &s_rx[i];
        if (!rx->buf) continue;
        uart_inst_t* uart = UART_INSTANCE(i);
        uint32_t head = rx->head.load(std::memory_order_relaxed);
        uint32_t tail = rx->tail.load(std::memory_order_acquire);
        while (uart_is_readable(uart)) {
            auto c = static_cast<uint8_t>(uart_get_hw(uart)->dr);
            if (head - tail < MIK_UART_RX_BUF_SIZE) rx->buf[head++ % MIK_UART_RX_BUF_SIZE] = c;
        }
        rx->head.store(head, std::memory_order_release);
    }
}

/* ── Helpers ──────────────────────────────────────────────────────── */

static MIKUartState* mik__uart_get(JSContext* ctx, JSValue this_val) {
    return static_cast<MIKUartState*>(JS_GetOpaque2(ctx, this_val, mik_uart_class_id));
}

/* GPIO n is TX when even and RX when odd, of UART ((n + 4) / 8) % 2. On RP2350
 * GPIO n with n % 4 of 2 or 3 reaches it through UART_AUX. Returns the
 * InvalidGpio Result unless `gpio` exists and has that role, else JS_UNDEFINED.
 * -1 is an unused pin. */
static JSValue mik__uart_check_gpio(JSContext* ctx, int gpio, int port, bool is_tx) {
    if (gpio == -1) return JS_UNDEFINED;
    const char* chip = MIK_GetPlatform()->get_chip_name();
    if (gpio < 0 || gpio >= static_cast<int>(NUM_BANK0_GPIOS))
        return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s", gpio,
                                     chip);
    bool ok = (((gpio + 4) >> 3) & 1) == port && ((gpio & 1) == 0) == is_tx;
#if PICO_RP2040
    ok = ok && (gpio & 2) == 0;
#endif
    if (!ok)
        return mik__result_err_named(ctx, "InvalidGpio",
                                     "GPIO %d cannot be %s of UART port %d on %s", gpio,
                                     is_tx ? "TX" : "RX", port, chip);
    return JS_UNDEFINED;
}

/* Gives a pad back as it was at reset: no function, pull-down on. */
static void mik__uart_pad_reset(int gpio) {
    if (gpio < 0) return;
    gpio_deinit(gpio);
    gpio_set_pulls(gpio, false, true);
}

/* Stops tracking, stops the UART and releases the GPIO pins. */
static void mik__uart_release(MIKRuntime* mik_rt, MIKUartState* s) {
    mik__uart_untrack(mik_rt, s);
    if (s->rx_pin >= 0) {
        uart_set_irqs_enabled(s->uart, false, false);
        irq_set_enabled(UART_IRQ_NUM(s->uart), false);
        irq_remove_handler(UART_IRQ_NUM(s->uart), mik__uart_irq);
        /* Clear before freeing: the other port's interrupt drains every port
         * that has a buffer. */
        uint8_t* buf = s_rx[s->port].buf;
        s_rx[s->port].buf = nullptr;
        free(buf);
    }
    /* A write returns once its data is in the TX FIFO; send that before the reset. */
    if (s->tx_pin >= 0) uart_tx_wait_blocking(s->uart);
    uart_deinit(s->uart);
    mik__uart_pad_reset(s->tx_pin);
    mik__uart_pad_reset(s->rx_pin);
    s_port_active[s->port] = false;
    const int gpios[] = {s->tx_pin, s->rx_pin};
    MIK_ReleaseGpios(gpios, countof(gpios), "Uart");
    s->active = false;
}

/* True when the handle was ended; the first such call prints a warning. */
static bool mik__uart_ended(MIKUartState* s, const char* call) {
    if (s->active) return false;
    mik__warn_after_end(&s->warned_after_end, "Uart", s->port, call, "port");
    return true;
}

/* ── Finalizer ────────────────────────────────────────────────────── */

static void mik__uart_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKUartState*>(JS_GetOpaque(val, mik_uart_class_id));
    if (!s) return;
    /* Untracks too, so the loop consumer never reads a freed handle. */
    if (s->active) mik__uart_release(static_cast<MIKRuntime*>(JS_GetRuntimeOpaque(rt)), s);
    /* Only at runtime teardown can a handle with a pending read be collected. */
    if (!JS_IsUndefined(s->read_promise.p)) MIK_FreePromiseRT(rt, &s->read_promise);
    /* Teardown frees a cycle in list order, so an iterator can outlive us. */
    if (s->iter) mik__uart_iter_detach(s->iter);
    free(s);
}

static JSClassDef mik_uart_class = {
    .class_name = "Uart",
    .finalizer = mik__uart_finalizer,
};

/* ── Factory ──────────────────────────────────────────────────────── */

/* Uart(port, {tx?, rx?, baudRate}) → Result<Uart, UartError> */
static JSValue js_uart(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t port;
    JSValueConst options;
    int32_t tx32 = -1, rx32 = -1;
    double baud_rate;
    if (mik__to_int_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, "port", &port) ||
        mik__options_arg(ctx, argc, argv, 1, true, &options) ||
        mik__int_option(ctx, options, "tx", false, &tx32) ||
        mik__int_option(ctx, options, "rx", false, &rx32) ||
        mik__number_option(ctx, options, "baudRate", true, &baud_rate))
        return JS_EXCEPTION;
    int tx = tx32, rx = rx32;
    if (tx < 0 && rx < 0) return JS_ThrowTypeError(ctx, "Uart requires at least one of tx or rx");

    const char* chip = MIK_GetPlatform()->get_chip_name();
    if (port < 0 || port >= MIK_UART_PORTS)
        return mik__result_err_named(ctx, "InvalidParam", "port must be 0 to %d on %s, got %d",
                                     MIK_UART_PORTS - 1, chip, (int)port);
    /* The PL011 divisor: 16 clk_peri cycles per bit at most, 16 * 65535 at least. */
    const uint32_t clk = clock_get_hz(clk_peri);
    const uint32_t max_baud = clk / 16;
    const uint32_t min_baud = clk / (16 * 65535) + 1;
    if (!(baud_rate >= min_baud && baud_rate <= max_baud && std::trunc(baud_rate) == baud_rate))
        return mik__result_err_named(ctx, "InvalidParam",
                                     "baudRate must be a whole number from %u to %u on %s, got %g",
                                     (unsigned)min_baud, (unsigned)max_baud, chip, baud_rate);
    JSValue invalid = mik__uart_check_gpio(ctx, tx, port, true);
    if (JS_IsUndefined(invalid)) invalid = mik__uart_check_gpio(ctx, rx, port, false);
    if (!JS_IsUndefined(invalid)) return invalid;
    const int gpios[] = {tx, rx};
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, countof(gpios), "Uart");
    if (!JS_IsUndefined(claim_failed)) return claim_failed;

    /* On ESP32 installing a driver on the console's port fails the same way. */
    if (port == MIK__UART_CONSOLE_PORT || s_port_active[port]) {
        MIK_ReleaseGpios(gpios, countof(gpios), "Uart");
        return mik__result_err_named(ctx, "DriverInstallFailed", "UART port %d is %s on %s",
                                     (int)port,
                                     s_port_active[port] ? "already in use" : "the console", chip);
    }

    auto* s = static_cast<MIKUartState*>(calloc(1, sizeof(MIKUartState)));
    /* RX buffer only if we have an RX pin; no TX buffer (writes block until done) */
    uint8_t* rx_buf = rx >= 0 ? static_cast<uint8_t*>(malloc(MIK_UART_RX_BUF_SIZE)) : nullptr;
    if (!s || (rx >= 0 && !rx_buf)) {
        free(s);
        free(rx_buf);
        MIK_ReleaseGpios(gpios, countof(gpios), "Uart");
        return mik__panic_oom(ctx, "uart state");
    }
    s->uart = UART_INSTANCE(port);
    s->port = port;
    s->tx_pin = tx;
    s->rx_pin = rx;
    s->active = true;
    MIK_ClearPromise(ctx, &s->read_promise);

    JSValue obj = JS_NewObjectClass(ctx, mik_uart_class_id);
    if (JS_IsException(obj)) {
        MIK_ReleaseGpios(gpios, countof(gpios), "Uart");
        free(rx_buf);
        free(s);
        return obj;
    }

    /* 8N1 with FIFOs on. Pins after init, so TX already idles high. */
    uart_init(s->uart, static_cast<uint>(baud_rate));
    if (tx >= 0) {
        /* No pull-down (the reset default) against the idle high. */
        gpio_disable_pulls(tx);
        gpio_set_function(tx, UART_FUNCSEL_NUM(s->uart, tx));
    }
    if (rx >= 0) {
        /* An unconnected RX line then idles high instead of reading a break. */
        gpio_pull_up(rx);
        gpio_set_function(rx, UART_FUNCSEL_NUM(s->uart, rx));
        MIKUartRx* ring = &s_rx[port];
        ring->head.store(0, std::memory_order_relaxed);
        ring->tail.store(0, std::memory_order_relaxed);
        ring->buf = rx_buf;
        irq_set_exclusive_handler(UART_IRQ_NUM(s->uart), mik__uart_irq);
        irq_set_enabled(UART_IRQ_NUM(s->uart), true);
        uart_set_irqs_enabled(s->uart, true, false);
    }
    s_port_active[port] = true;

    JS_SetOpaque(obj, s);
    mik__uart_track(MIK_GetRuntime(ctx), s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* ── Methods ──────────────────────────────────────────────────────── */

/* Forward decls — bodies live with the iterator class. */
static JSValue mik__uart_iter_done(JSContext* ctx);
static void mik__uart_iter_mark_ended(MIKUartIterState* it);

/* end() — stops the UART; a pending read completes. Calling it again does nothing. */
static JSValue js_uart_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__uart_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (!s->active) return JS_UNDEFINED;

    /* An active read() iterator completes: an awaiting next() resolves with
     * {done:true}, and later next() calls see the sticky `ended` flag. */
    if (s->reading) {
        if (MIK_IsPromisePending(ctx, &s->read_promise)) {
            JSValue done = mik__uart_iter_done(ctx);
            MIK_ResolvePromise(ctx, &s->read_promise, 1, &done);
            MIK_ClearPromise(ctx, &s->read_promise);
        }
        if (s->iter) mik__uart_iter_mark_ended(s->iter);
        s->reading = false;
    }

    mik__uart_release(MIK_GetRuntime(ctx), s);
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

static JSValue js_uart_write(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__uart_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    size_t data_len;
    uint8_t* data = mik__bytes_arg(ctx, argv[0], "data", &data_len);
    if (!data) return JS_EXCEPTION;
    if (mik__uart_ended(s, "write()")) return mik__result_ok_void(ctx);
    if (s->tx_pin < 0) return mik__result_err_tag(ctx, "NoTxPin");

    uart_write_blocking(s->uart, data, data_len);
    return mik__result_ok_void(ctx);
}

/* ── Async iterator for read() ────────────────────────────────────── */

/* The iterator object holds a reference back to the Uart state.
 * next() either returns buffered data synchronously or creates a promise.
 * return() cancels the pending read. */

static JSClassID mik_uart_iter_class_id;

struct MIKUartIterState {
    /* Borrowed pointer into the Uart instance's opaque state. `uart_jsval`
     * keeps the Uart alive, except when runtime teardown frees both as a
     * cycle: then the Uart's finalizer nulls this pointer. */
    MIKUartState* uart;
    JSValue uart_jsval;
    bool ended;  // sticky: once true, next() returns {done:true} immediately
};

static void mik__uart_iter_finalizer(JSRuntime* rt, JSValue val) {
    auto* it = static_cast<MIKUartIterState*>(JS_GetOpaque(val, mik_uart_iter_class_id));
    if (!it) return;
    /* it->uart is null after iterator.return() or the Uart's finalizer. */
    if (it->uart && it->uart->iter == it) {
        it->uart->reading = false;
        it->uart->iter = nullptr;
    }
    JS_FreeValueRT(rt, it->uart_jsval);
    free(it);
}

static void mik__uart_iter_mark_ended(MIKUartIterState* it) {
    if (it) it->ended = true;
}

static void mik__uart_iter_detach(MIKUartIterState* it) { it->uart = nullptr; }

static void mik__uart_iter_gc_mark(JSRuntime* rt, JSValue val, JS_MarkFunc* mark_func) {
    auto* it = static_cast<MIKUartIterState*>(JS_GetOpaque(val, mik_uart_iter_class_id));
    if (!it) return;
    JS_MarkValue(rt, it->uart_jsval, mark_func);
}

static JSClassDef mik_uart_iter_class = {
    .class_name = "UartIterator",
    .finalizer = mik__uart_iter_finalizer,
    .gc_mark = mik__uart_iter_gc_mark,
};

/* Build {done:false, value: Result<Uint8Array, UartError>} wrapper. Takes
 * ownership of the inner Result value. */
static JSValue mik__uart_iter_yield(JSContext* ctx, JSValue inner_result) {
    JSValue out = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(ctx, out, "done", JS_FALSE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, out, "value", inner_result, JS_PROP_C_W_E);
    return out;
}

static JSValue mik__uart_iter_done(JSContext* ctx) {
    JSValue out = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(ctx, out, "done", JS_TRUE, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, out, "value", JS_UNDEFINED, JS_PROP_C_W_E);
    return out;
}

/* Try to read available data and return {done:false, value: ok(Uint8Array)}
 * synchronously, or JS_UNDEFINED if no data is buffered yet. */
static JSValue mik__uart_try_read(JSContext* ctx, MIKUartState* s) {
    MIKUartRx* rx = &s_rx[s->port];
    uint32_t tail = rx->tail.load(std::memory_order_relaxed);
    uint32_t buffered = rx->head.load(std::memory_order_acquire) - tail;
    if (buffered == 0) return JS_UNDEFINED;  // sentinel: no data

    auto* buf = static_cast<uint8_t*>(js_malloc(ctx, buffered));
    if (!buf) return JS_EXCEPTION;

    /* The ring may wrap, so copy in up to two runs. */
    uint32_t start = tail % MIK_UART_RX_BUF_SIZE;
    uint32_t first = std::min<uint32_t>(buffered, MIK_UART_RX_BUF_SIZE - start);
    memcpy(buf, rx->buf + start, first);
    memcpy(buf + first, rx->buf, buffered - first);
    rx->tail.store(tail + buffered, std::memory_order_release);

    JSValue arr = MIK_NewUint8Array(ctx, buf, buffered);
    return mik__uart_iter_yield(ctx, mik__result_ok(ctx, arr));
}

static JSValue js_uart_iter_next(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* it = static_cast<MIKUartIterState*>(JS_GetOpaque2(ctx, this_val, mik_uart_iter_class_id));
    if (!it) return JS_EXCEPTION;

    if (it->ended || !it->uart || !it->uart->active) {
        it->ended = true;
        JSValue done_result = mik__uart_iter_done(ctx);
        return MIK_NewResolvedPromise(ctx, 1, &done_result);
    }

    MIKUartState* s = it->uart;

    /* A next() still waiting gets the data first; a second call shares its
     * promise instead of dropping it (Promise.race in a loop). */
    if (MIK_IsPromisePending(ctx, &s->read_promise)) return JS_DupValue(ctx, s->read_promise.p);

    /* Try synchronous read first */
    JSValue sync_result = mik__uart_try_read(ctx, s);
    if (JS_IsException(sync_result)) return sync_result;
    if (!JS_IsUndefined(sync_result)) {
        /* Async iterator protocol requires next() to return a Promise */
        return MIK_NewResolvedPromise(ctx, 1, &sync_result);
    }

    /* No data available: create a promise, resolved by loop consumer */
    JSValue promise = MIK_InitPromise(ctx, &s->read_promise);
    return promise;
}

static JSValue js_uart_iter_return(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* it = static_cast<MIKUartIterState*>(JS_GetOpaque2(ctx, this_val, mik_uart_iter_class_id));
    if (!it) return JS_EXCEPTION;
    it->ended = true;

    if (it->uart && it->uart->iter == it) {
        /* Cancel pending read promise: resolve with {done: true} to cleanly end the iteration */
        if (MIK_IsPromisePending(ctx, &it->uart->read_promise)) {
            JSValue done_result = mik__uart_iter_done(ctx);
            MIK_ResolvePromise(ctx, &it->uart->read_promise, 1, &done_result);
            MIK_ClearPromise(ctx, &it->uart->read_promise);
        }
        it->uart->reading = false;
        it->uart->iter = nullptr;
    }
    it->uart = nullptr;

    JSValue result = mik__uart_iter_done(ctx);
    return MIK_NewResolvedPromise(ctx, 1, &result);
}

/* [Symbol.asyncIterator]() on the iterator prototype: the iterator is its own iterable. */
static JSValue js_uart_iter_self(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry mik_uart_iter_proto_funcs[] = {
    MIK_CFUNC_DEF("next", 0, js_uart_iter_next),
    MIK_CFUNC_DEF("return", 0, js_uart_iter_return),
};

/* read() method on the Uart class — returns Result<AsyncIterable, UartError> */
static JSValue js_uart_read(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__uart_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    bool ended = mik__uart_ended(s, "read()");
    if (!ended) {
        if (s->rx_pin < 0) return mik__result_err_tag(ctx, "NoRxPin");
        if (s->reading) return mik__result_err_tag(ctx, "AlreadyReading");
    }

    auto* it = static_cast<MIKUartIterState*>(calloc(1, sizeof(MIKUartIterState)));
    if (!it) {
        return mik__panic_oom(ctx, "uart iterator");
    }
    /* After end() the iterable completes on its first next(). */
    it->ended = ended;
    it->uart = ended ? nullptr : s;
    it->uart_jsval = ended ? JS_UNDEFINED : JS_DupValue(ctx, this_val);

    JSValue iter_obj = JS_NewObjectClass(ctx, mik_uart_iter_class_id);
    if (JS_IsException(iter_obj)) {
        JS_FreeValue(ctx, it->uart_jsval);
        free(it);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(iter_obj, it);
    if (!ended) {
        s->reading = true;
        s->iter = it;
    }

    return mik__result_ok(ctx, iter_obj);
}

/* ── Prototype ────────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik_uart_proto_funcs[] = {
    MIK_CFUNC_DEF("end", 0, js_uart_end),
    MIK_CFUNC_DEF("write", 1, js_uart_write),
    MIK_CFUNC_DEF("read", 0, js_uart_read),
};

/* ── Module init ──────────────────────────────────────────────────── */

static int mik__uart_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "Uart", JS_NewCFunction(ctx, js_uart, "Uart", 2));
    return 0;
}

static JSModuleDef* mik__uart_init(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik__uart_slot < 0) mik__uart_slot = MIK_ReserveModuleSlot();

    /* Allocate per-runtime slot data */
    auto* slot_data = static_cast<MIKUartSlot*>(calloc(1, sizeof(MIKUartSlot)));
    if (!slot_data) {
        mik__panic_oom(ctx, "uart slot data");
        return nullptr;
    }
    mik__uart_slot_data(mik_rt) = slot_data;

    JSRuntime* rt = JS_GetRuntime(ctx);

    /* Register Uart class */
    MIK_NewClassID(rt, &mik_uart_class_id);
    JS_NewClass(rt, mik_uart_class_id, &mik_uart_class);

    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik_uart_proto_funcs, countof(mik_uart_proto_funcs));
    JS_SetClassProto(ctx, mik_uart_class_id, proto);

    /* Register iterator class */
    MIK_NewClassID(rt, &mik_uart_iter_class_id);
    JS_NewClass(rt, mik_uart_iter_class_id, &mik_uart_iter_class);

    JSValue iter_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, iter_proto, mik_uart_iter_proto_funcs,
                               countof(mik_uart_iter_proto_funcs));
    /* Once on the prototype, so for await works on the iterator itself. */
    JSAtom iter_atom = mik__async_iterator_atom(ctx);
    JS_DefinePropertyValue(ctx, iter_proto, iter_atom,
                           JS_NewCFunction(ctx, js_uart_iter_self, "[Symbol.asyncIterator]", 0),
                           JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
    JS_FreeAtom(ctx, iter_atom);
    JS_SetClassProto(ctx, mik_uart_iter_class_id, iter_proto);

    /* Register module */
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/uart", mik__uart_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "Uart");
    return m;
}

/* ── Event loop: check for incoming UART data ─────────────────────── */

static void mik__uart_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* slot = mik__uart_slot_data(mik_rt);
    if (!slot) return;

    for (int i = 0; i < slot->count; i++) {
        MIKUartState* s = slot->instances[i];
        if (!s || !s->reading || !s->active) continue;
        if (!MIK_IsPromisePending(ctx, &s->read_promise)) continue;

        JSValue result = mik__uart_try_read(ctx, s);
        if (JS_IsUndefined(result)) continue;
        if (JS_IsException(result)) {
            /* Out of memory: the bytes stay buffered for the next pass. */
            JS_FreeValue(ctx, JS_GetException(ctx));
            continue;
        }
        MIK_ResolvePromise(ctx, &s->read_promise, 1, &result);
        MIK_ClearPromise(ctx, &s->read_promise);
    }
}

static void mik__uart_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* slot = mik__uart_slot_data(mik_rt);
    if (!slot) return;

    for (int i = 0; i < slot->count; i++) {
        MIKUartState* s = slot->instances[i];
        if (!s) continue;
        if (s->reading && MIK_IsPromisePending(ctx, &s->read_promise)) {
            MIK_FreePromise(ctx, &s->read_promise);
            MIK_ClearPromise(ctx, &s->read_promise);
        }
    }

    free(slot);
    mik__uart_slot_data(mik_rt) = nullptr;
}

MIK__REGISTER_PUBLIC_MODULE(uart, "mikro/uart", mik__uart_init, mik__uart_consume,
                            mik__uart_destroy)
