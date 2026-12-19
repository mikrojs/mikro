/* mikro/i2s for the RP2350, which has no I2S peripheral: the contract of the
 * ESP32 module (mik_i2s.cpp in @mikrojs/firmware) on a PIO state machine.
 * The PIO programs follow MicroPython's rp2 port (MIT): BCLK and WS are the
 * program's side-set pins, so WS is the GPIO after BCLK. A data DMA channel
 * takes turns on the halves of a buffer, restarted on the other half by a
 * control channel, and its interrupt moves each finished half to or from a
 * ring buffer. The JS task fills (TX) or drains (RX) that ring. Standard
 * Philips mode only, one direction per port. */

#include <atomic>
#include <cmath>
#include <cstring>

#include "FreeRTOS.h"
#include "task.h"

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"

#define MIK_I2S_MAX_INSTANCES 2
#define MIK_I2S_TX_QUEUE_DEPTH 4
#define MIK_I2S_DEFAULT_DMA_FRAMES 240 /* ~5 ms @ 48 kHz */
#define MIK_I2S_DEFAULT_DMA_BUFFERS 4
/* capture() gives up after this long without a sample, like the ESP32's ~4 s. */
#define MIK_I2S_READ_TIMEOUT_US (4 * 1000 * 1000)

static JSClassID mik_i2s_class_id;
static int mik__i2s_slot = -1;

/* ── PIO programs (MicroPython's rp2 machine_i2s.c) ───────────────── */

/* Side-set bit 0 is BCLK, bit 1 is WS; two instructions per bit. Each TX FIFO
 * word is one sample (16-bit samples arrive replicated in both halfwords, and
 * the out shift takes the top 16 bits); each RX word is one 32-bit slot. */
static const uint16_t kWrite16[] = {59438, 24577, 2113, 28673, 63534, 28673, 6213, 24577};
static const uint16_t kWrite32[] = {59454, 24577, 2113, 28673, 63550, 28673, 6213, 24577};
static const uint16_t kRead32[] = {57406, 18433, 65, 22529, 61502, 22529, 4165, 18433};
static const pio_program_t kProgWrite16 = {kWrite16, count_of(kWrite16), -1};
static const pio_program_t kProgWrite32 = {kWrite32, count_of(kWrite32), -1};
static const pio_program_t kProgRead32 = {kRead32, count_of(kRead32), -1};

/* ── Hardware state (shared with the DMA interrupt) ───────────────── */

struct MIKI2sHw {
    bool tx;
    int sample_bytes; /* per slot, as DMA moves it: 2 or 4 */
    bool mono;        /* TX: each sample goes to both slots. RX: keep the left slot. */
    PIO pio;
    uint sm;
    uint offset;
    const pio_program_t* program;
    int dma[2]; /* data, control */
    /* The control channel's source: the halves' addresses, read in a ring. */
    alignas(8) uint32_t half_addrs[2];
    uint8_t* halves; /* two DMA buffers of half_bytes, back to back */
    size_t half_bytes;
    /* Single producer, single consumer: TX is filled by the JS task and drained
     * by the interrupt, RX the other way round. Byte indexes run modulo twice
     * the size, so a full ring and an empty one differ. */
    uint8_t* ring;
    size_t ring_bytes;
    std::atomic<size_t> head; /* written */
    std::atomic<size_t> tail; /* read */
};

static size_t mik__i2s_used(const MIKI2sHw* h, size_t head, size_t tail) {
    return (head + 2 * h->ring_bytes - tail) % (2 * h->ring_bytes);
}

static size_t mik__i2s_advance(const MIKI2sHw* h, size_t index, size_t n) {
    return (index + n) % (2 * h->ring_bytes);
}

/* By port, for the interrupt: port N uses DMA_IRQ_N. */
static MIKI2sHw* volatile s_hw[MIK_I2S_MAX_INSTANCES];

/* TX, in the interrupt: the next half from the ring, silence where it runs dry. */
static void mik__i2s_fill_half(MIKI2sHw* h, uint8_t* half) {
    size_t tail = h->tail.load(std::memory_order_relaxed);
    size_t n = mik__i2s_used(h, h->head.load(std::memory_order_acquire), tail);
    if (n > h->half_bytes) n = h->half_bytes;
    size_t at = tail % h->ring_bytes;
    size_t first = h->ring_bytes - at < n ? h->ring_bytes - at : n;
    memcpy(half, h->ring + at, first);
    memcpy(half + first, h->ring, n - first);
    memset(half + n, 0, h->half_bytes - n);
    h->tail.store(mik__i2s_advance(h, tail, n), std::memory_order_release);
}

/* RX, in the interrupt: a finished half into the ring (left slots only when
 * mono). What does not fit is dropped; capture() skips the backlog first. */
static void mik__i2s_empty_half(MIKI2sHw* h, const uint8_t* half) {
    size_t head = h->head.load(std::memory_order_relaxed);
    size_t room = h->ring_bytes - mik__i2s_used(h, head, h->tail.load(std::memory_order_acquire));
    size_t step = h->mono ? 2 * sizeof(int32_t) : sizeof(int32_t);
    size_t at = head % h->ring_bytes;
    size_t n = 0;
    for (size_t i = 0; i < h->half_bytes && room - n >= sizeof(int32_t); i += step) {
        memcpy(h->ring + at, half + i, sizeof(int32_t));
        at += sizeof(int32_t);
        if (at == h->ring_bytes) at = 0;
        n += sizeof(int32_t);
    }
    h->head.store(mik__i2s_advance(h, head, n), std::memory_order_release);
}

static void mik__i2s_dma_irq(uint irq_index) {
    MIKI2sHw* h = s_hw[irq_index];
    if (!h) return;
    uint ch = static_cast<uint>(h->dma[0]);
    if (!dma_irqn_get_channel_status(irq_index, ch)) return;
    dma_irqn_acknowledge_channel(irq_index, ch);
    /* The half the data channel is in, or is about to restart (one past the
     * end counts as half 0); the other one is finished. */
    uintptr_t at = h->tx ? dma_hw->ch[ch].read_addr : dma_hw->ch[ch].write_addr;
    size_t busy = (at - reinterpret_cast<uintptr_t>(h->halves)) / h->half_bytes % 2;
    uint8_t* half = h->halves + (1 - busy) * h->half_bytes;
    if (h->tx) {
        mik__i2s_fill_half(h, half);
    } else {
        mik__i2s_empty_half(h, half);
    }
}

static void mik__i2s_dma_irq0(void) {
    mik__i2s_dma_irq(0);
}

static void mik__i2s_dma_irq1(void) {
    mik__i2s_dma_irq(1);
}

static const irq_handler_t kIrqHandlers[MIK_I2S_MAX_INSTANCES] = {mik__i2s_dma_irq0,
                                                                    mik__i2s_dma_irq1};

/* ── State ────────────────────────────────────────────────────────── */

/* One pending TX write: a copy of the not-yet-queued tail of a write() call,
 * plus the promise that resolves once all of it is in the ring. */
struct MIKI2sTxChunk {
    uint8_t* data; /* js_malloc'd */
    size_t len;
    size_t off; /* bytes already in the ring */
    MIKPromise promise;
};

struct MIKI2sState {
    MIKRuntime* rt; /* owning runtime, so the finalizer can untrack */
    int port;
    int bits; /* 16 or 32 */
    bool stereo;
    int bclk;
    int ws;
    int dout; /* -1 if no TX */
    int din;  /* -1 if no RX */
    bool active;
    bool warned_after_end;
    MIKI2sHw hw;

    MIKI2sTxChunk tx_queue[MIK_I2S_TX_QUEUE_DEPTH];
    int tx_head;
    int tx_count;
};

struct MIKI2sSlot {
    MIKI2sState* instances[MIK_I2S_MAX_INSTANCES];
    int count;
};

static inline MIKI2sSlot*& mik__i2s_slot_data(MIKRuntime* rt) {
    return reinterpret_cast<MIKI2sSlot*&>(rt->module_data[mik__i2s_slot]);
}

static bool mik__i2s_track(JSContext* ctx, MIKI2sState* s) {
    auto* slot = mik__i2s_slot_data(MIK_GetRuntime(ctx));
    if (!slot || slot->count >= MIK_I2S_MAX_INSTANCES) return false;
    slot->instances[slot->count++] = s;
    return true;
}

static void mik__i2s_untrack_slot(MIKI2sSlot* slot, MIKI2sState* s) {
    if (!slot) return;
    for (int i = 0; i < slot->count; i++) {
        if (slot->instances[i] == s) {
            slot->instances[i] = slot->instances[--slot->count];
            return;
        }
    }
}

static void mik__i2s_untrack(JSContext* ctx, MIKI2sState* s) {
    mik__i2s_untrack_slot(mik__i2s_slot_data(MIK_GetRuntime(ctx)), s);
}

/* ── Helpers ──────────────────────────────────────────────────────── */

static MIKI2sState* mik__i2s_get(JSContext* ctx, JSValue this_val) {
    return static_cast<MIKI2sState*>(JS_GetOpaque2(ctx, this_val, mik_i2s_class_id));
}

/* True when the handle was ended; the first such call prints a warning. */
static bool mik__i2s_ended(MIKI2sState* s, const char* call) {
    if (s->active) return false;
    mik__warn_after_end(&s->warned_after_end, "I2s", s->port, call, "port");
    return true;
}

/* Reads options.<name> as one of two strings: *out is true for `second`. A
 * missing value leaves *out. Returns -1 with a TypeError pending. */
static int mik__i2s_choice_option(JSContext* ctx, JSValueConst options, const char* name,
                                  const char* first, const char* second, bool* out) {
    JSValue v = JS_GetPropertyStr(ctx, options, name);
    if (JS_IsException(v)) return -1;
    if (JS_IsUndefined(v)) return 0;
    const char* str = JS_IsString(v) ? JS_ToCString(ctx, v) : nullptr;
    JS_FreeValue(ctx, v);
    int rc = 0;
    if (str && strcmp(str, first) == 0) {
        *out = false;
    } else if (str && strcmp(str, second) == 0) {
        *out = true;
    } else {
        JS_ThrowTypeError(ctx, "%s must be '%s' or '%s'", name, first, second);
        rc = -1;
    }
    JS_FreeCString(ctx, str);
    return rc;
}

/* JS_UNDEFINED for a whole number from 1 to `max`, else the InvalidParam Result. */
static JSValue mik__i2s_check_count(JSContext* ctx, const char* name, double value, double max) {
    if (value >= 1 && value <= max && std::trunc(value) == value) return JS_UNDEFINED;
    return mik__result_err_named(ctx, "InvalidParam",
                                 "%s must be a whole number from 1 to %.0f, got %g", name, max,
                                 value);
}

/* Backing-store hook for the sample buffer: size 0 means free. */
static void* mik__i2s_buf_realloc(JSRuntime* rt, void* opaque, void* ptr, size_t size) {
    if (size == 0) {
        js_free_rt(rt, ptr);
        return nullptr;
    }
    return js_realloc_rt(rt, ptr, size);
}

/* write() returns Promise<Result>; settle synchronously for the immediate
 * cases. Consumes `value`. */
static JSValue mik__i2s_resolved(JSContext* ctx, JSValue value) {
    return MIK_NewResolvedPromise(ctx, 1, &value);
}

/* An Int16Array that owns `data` (a whole number of int16 samples). */
static JSValue mik__i2s_new_samples(JSContext* ctx, uint8_t* data, size_t bytes) {
    JSValue ab = JS_NewArrayBuffer(ctx, data, bytes, 0, mik__i2s_buf_realloc, nullptr, false);
    if (JS_IsException(ab)) {
        js_free(ctx, data);
        return ab;
    }
    /* The constructor reads offset and length whatever argc says. */
    JSValueConst args[3] = {ab, JS_UNDEFINED, JS_UNDEFINED};
    JSValue ta = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_INT16);
    JS_FreeValue(ctx, ab);
    return ta;
}

/* ── PIO and DMA ──────────────────────────────────────────────────── */

/* Stops the state machine and the DMA and frees everything start() took.
 * Safe on a partly started port. */
static void mik__i2s_stop(MIKI2sState* s) {
    MIKI2sHw* h = &s->hw;
    uint irq_index = static_cast<uint>(s->port);
    if (h->program) pio_sm_set_enabled(h->pio, h->sm, false);
    if (h->dma[0] >= 0) {
        dma_irqn_set_channel_enabled(irq_index, static_cast<uint>(h->dma[0]), false);
    }
    /* The interrupt handler goes first, so it never reads a released channel. */
    if (s_hw[s->port] == h) {
        s_hw[s->port] = nullptr;
        irq_remove_handler(DMA_IRQ_0 + irq_index, kIrqHandlers[s->port]);
        /* With no handler left, a stray interrupt would hit the unhandled vector. */
        if (!irq_has_shared_handler(DMA_IRQ_0 + irq_index)) {
            irq_set_enabled(DMA_IRQ_0 + irq_index, false);
        }
    }
    if (h->dma[0] >= 0) {
        uint ch = static_cast<uint>(h->dma[0]);
        /* Unchain first, or the abort can trigger the control channel. */
        dma_channel_config c = dma_get_channel_config(ch);
        channel_config_set_chain_to(&c, ch);
        dma_channel_set_config(ch, &c, false);
    }
    /* Control first: it triggers the data channel. */
    for (int k = 1; k >= 0; k--) {
        if (h->dma[k] < 0) continue;
        dma_channel_abort(static_cast<uint>(h->dma[k]));
        dma_irqn_acknowledge_channel(irq_index, static_cast<uint>(h->dma[k]));
        dma_channel_unclaim(static_cast<uint>(h->dma[k]));
        h->dma[k] = -1;
    }
    if (h->program) {
        pio_sm_set_consecutive_pindirs(h->pio, h->sm, s->bclk, 2, false);
        pio_remove_program_and_unclaim_sm(h->program, h->pio, h->sm, h->offset);
        h->program = nullptr;
    }
    /* The app restarts in process, so the pads go back to their reset state. */
    const int pins[] = {s->bclk, s->ws, s->dout, s->din};
    for (int pin : pins) {
        if (pin < 0) continue;
        gpio_deinit(pin);
        gpio_set_pulls(pin, false, true);
    }
    free(h->halves);
    h->halves = nullptr;
    free(h->ring);
    h->ring = nullptr;
}

/* Starts the state machine and the DMA. Returns nullptr, or why it failed. */
static const char* mik__i2s_start(MIKI2sState* s, uint32_t sample_rate, int dma_frames,
                                  int dma_buffers) {
    MIKI2sHw* h = &s->hw;
    h->tx = s->dout >= 0;
    h->mono = !s->stereo;
    /* RX always reads 32-bit slots, as I2S microphones send. */
    int slot_bits = h->tx ? s->bits : 32;
    h->sample_bytes = slot_bits / 8;
    h->dma[0] = h->dma[1] = -1;
    h->program = nullptr;

    /* js_i2s checked the range. */
    float pio_hz = static_cast<float>(sample_rate) * 2 * slot_bits * 2;
    float clkdiv = static_cast<float>(clock_get_hz(clk_sys)) / pio_hz;

    /* One DMA buffer holds dma_frames stereo frames; the ring holds dma_buffers
     * of them (left slots only for mono RX). */
    h->half_bytes = static_cast<size_t>(dma_frames) * 2 * h->sample_bytes;
    h->ring_bytes = static_cast<size_t>(dma_buffers) * h->half_bytes / (!h->tx && h->mono ? 2 : 1);
    h->halves = static_cast<uint8_t*>(calloc(2, h->half_bytes));
    h->ring = static_cast<uint8_t*>(malloc(h->ring_bytes));
    h->head.store(0);
    h->tail.store(0);
    if (!h->halves || !h->ring) return "out of memory";

    const pio_program_t* program =
        !h->tx ? &kProgRead32 : s->bits == 16 ? &kProgWrite16 : &kProgWrite32;
    int data_pin = h->tx ? s->dout : s->din;
    int lo = data_pin < s->bclk ? data_pin : s->bclk;
    int hi = data_pin > s->ws ? data_pin : s->ws;
    /* Any PIO block that reaches the pins; the wireless driver may hold one. */
    if (!pio_claim_free_sm_and_add_program_for_gpio_range(program, &h->pio, &h->sm, &h->offset,
                                                          lo, hi - lo + 1, true)) {
        return "no free PIO state machine or program space";
    }
    h->program = program;
    for (int k = 0; k < 2; k++) {
        h->dma[k] = dma_claim_unused_channel(false);
        if (h->dma[k] < 0) return "no free DMA channels";
    }

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_clkdiv(&c, clkdiv);
    if (h->tx) {
        sm_config_set_out_pins(&c, data_pin, 1);
        sm_config_set_out_shift(&c, false, true, slot_bits);
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    } else {
        sm_config_set_in_pins(&c, data_pin);
        sm_config_set_in_shift(&c, false, true, slot_bits);
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    }
    sm_config_set_sideset(&c, 2, false, false);
    sm_config_set_sideset_pins(&c, s->bclk);
    sm_config_set_wrap(&c, h->offset, h->offset + program->length - 1);
    pio_sm_init(h->pio, h->sm, h->offset, &c);
    pio_sm_set_pins_with_mask(h->pio, h->sm, 0, (1u << s->bclk) | (1u << s->ws) | (1u << data_pin));
    pio_sm_set_consecutive_pindirs(h->pio, h->sm, s->bclk, 2, true);
    pio_sm_set_consecutive_pindirs(h->pio, h->sm, data_pin, 1, h->tx);
    pio_gpio_init(h->pio, s->bclk);
    pio_gpio_init(h->pio, s->ws);
    pio_gpio_init(h->pio, data_pin);

    /* The data channel chains to a control channel that restarts it on the
     * other half, so the DMA never waits on the interrupt and never leaves the
     * halves; a late interrupt only drops or repeats samples. The interrupt
     * refills (TX) or empties (RX) the finished half. */
    enum dma_channel_transfer_size size = h->sample_bytes == 2 ? DMA_SIZE_16 : DMA_SIZE_32;
    uint transfers = static_cast<uint>(h->half_bytes / h->sample_bytes);
    uint irq_index = static_cast<uint>(s->port);
    uint data = static_cast<uint>(h->dma[0]);
    uint ctrl = static_cast<uint>(h->dma[1]);
    for (int k = 0; k < 2; k++) {
        h->half_addrs[k] = reinterpret_cast<uintptr_t>(h->halves + k * h->half_bytes);
    }
    dma_channel_config dc = dma_channel_get_default_config(data);
    channel_config_set_transfer_data_size(&dc, size);
    channel_config_set_chain_to(&dc, ctrl);
    channel_config_set_dreq(&dc, pio_get_dreq(h->pio, h->sm, h->tx));
    channel_config_set_read_increment(&dc, h->tx);
    channel_config_set_write_increment(&dc, !h->tx);
    if (h->tx) {
        dma_channel_configure(data, &dc, &h->pio->txf[h->sm], h->halves, transfers, false);
    } else {
        dma_channel_configure(data, &dc, h->halves, &h->pio->rxf[h->sm], transfers, false);
    }
    /* One word per run, from half_addrs wrapping at 8 bytes, into the data
     * channel's address alias that also triggers it. */
    dma_channel_config cc = dma_channel_get_default_config(ctrl);
    channel_config_set_transfer_data_size(&cc, DMA_SIZE_32);
    channel_config_set_read_increment(&cc, true);
    channel_config_set_write_increment(&cc, false);
    channel_config_set_ring(&cc, false, 3);
    volatile void* trigger = h->tx ? &dma_hw->ch[data].al3_read_addr_trig
                                   : &dma_hw->ch[data].al2_write_addr_trig;
    dma_channel_configure(ctrl, &cc, trigger, &h->half_addrs[1], 1, false);
    dma_irqn_acknowledge_channel(irq_index, data);
    dma_irqn_set_channel_enabled(irq_index, data, true);
    s_hw[s->port] = h;
    irq_add_shared_handler(DMA_IRQ_0 + irq_index, kIrqHandlers[s->port],
                           PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    irq_set_enabled(DMA_IRQ_0 + irq_index, true);

    dma_channel_start(data);
    pio_sm_set_enabled(h->pio, h->sm, true);
    return nullptr;
}

/* ── Finalizer ────────────────────────────────────────────────────── */

#define MIK__I2S_GPIOS(s) {(s)->bclk, (s)->ws, (s)->dout, (s)->din}

static void mik__i2s_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKI2sState*>(JS_GetOpaque(val, mik_i2s_class_id));
    if (!s) return;
    if (s->active) {
        mik__i2s_stop(s);
        const int gpios[] = MIK__I2S_GPIOS(s);
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
    }
    for (int i = 0; i < s->tx_count; i++) {
        MIKI2sTxChunk* c = &s->tx_queue[(s->tx_head + i) % MIK_I2S_TX_QUEUE_DEPTH];
        js_free_rt(rt, c->data);
    }
    if (s->rt) mik__i2s_untrack_slot(mik__i2s_slot_data(s->rt), s);
    delete s;
}

static JSClassDef mik_i2s_class = {
    .class_name = "I2s",
    .finalizer = mik__i2s_finalizer,
};

/* ── Factory ──────────────────────────────────────────────────────── */

static JSValue mik__i2s_init_failed(JSContext* ctx, const char* why) {
    return mik__result_err_named(ctx, "ChannelInitFailed", "I2S init failed: %s", why);
}

/* I2s(port, options) → Result<I2s, I2sError> */
static JSValue js_i2s(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    int32_t port;
    JSValueConst options;
    bool pdm = false;
    double sample_rate;
    int32_t bits = 16;
    int32_t bclk = -1, ws = -1, clk = -1, dout = -1, din = -1;
    double dma_frames = MIK_I2S_DEFAULT_DMA_FRAMES;
    double dma_buffers = MIK_I2S_DEFAULT_DMA_BUFFERS;
    if (mik__to_int_arg(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, "port", &port) ||
        mik__options_arg(ctx, argc, argv, 1, true, &options) ||
        mik__i2s_choice_option(ctx, options, "mode", "std", "pdm", &pdm) ||
        mik__number_option(ctx, options, "sampleRate", true, &sample_rate) ||
        mik__int_option(ctx, options, "bitsPerSample", false, &bits))
        return JS_EXCEPTION;
    if (bits != 16 && bits != 32) return JS_ThrowTypeError(ctx, "bitsPerSample must be 16 or 32");
    bool stereo = !pdm;
    if (mik__i2s_choice_option(ctx, options, "channels", "mono", "stereo", &stereo) ||
        mik__int_option(ctx, options, "dout", false, &dout) ||
        mik__int_option(ctx, options, "din", false, &din) ||
        (pdm ? mik__int_option(ctx, options, "clk", true, &clk)
             : mik__int_option(ctx, options, "bclk", true, &bclk) ||
                   mik__int_option(ctx, options, "ws", true, &ws)) ||
        mik__number_option(ctx, options, "dmaFrames", false, &dma_frames) ||
        mik__number_option(ctx, options, "dmaBuffers", false, &dma_buffers))
        return JS_EXCEPTION;
    if (pdm && din < 0) return JS_ThrowTypeError(ctx, "pdm mode requires a din pin");
    if (pdm && dout >= 0) return JS_ThrowTypeError(ctx, "pdm mode is receive-only (no dout)");
    if (dout < 0 && din < 0)
        return JS_ThrowTypeError(ctx, "I2s requires at least one of dout or din pins");
    const char* chip = MIK_GetPlatform()->get_chip_name();
    if (pdm)
        return mik__result_err_named(ctx, "ChannelInitFailed",
                                     "I2S init failed: PDM is not supported on %s", chip);
    if (dout >= 0 && din >= 0)
        return mik__result_err_named(ctx, "ChannelInitFailed",
                                     "I2S init failed: %s runs one direction per port: pass dout "
                                     "or din",
                                     chip);

    if (port < 0 || port >= MIK_I2S_MAX_INSTANCES) {
        return mik__result_err_named(ctx, "InvalidParam", "port must be 0 to %d on %s, got %d",
                                     MIK_I2S_MAX_INSTANCES - 1, chip, static_cast<int>(port));
    }
    JSValue invalid = mik__i2s_check_count(ctx, "sampleRate", sample_rate, UINT32_MAX);
    if (JS_IsUndefined(invalid))
        invalid = mik__i2s_check_count(ctx, "dmaFrames", dma_frames, 65535);
    if (JS_IsUndefined(invalid))
        invalid = mik__i2s_check_count(ctx, "dmaBuffers", dma_buffers, 64);
    if (!JS_IsUndefined(invalid)) return invalid;
    /* The PIO clock divider runs from 1 to under 65536, at 4 cycles per slot bit. */
    const uint32_t slot_cycles = 4 * (dout >= 0 ? bits : 32);
    const uint32_t sys_hz = clock_get_hz(clk_sys);
    const uint32_t max_rate = sys_hz / slot_cycles;
    const uint32_t min_rate = sys_hz / (65536 * slot_cycles) + 1;
    if (!(sample_rate >= min_rate && sample_rate <= max_rate))
        return mik__result_err_named(ctx, "InvalidParam",
                                     "sampleRate must be %u to %u on %s, got %g",
                                     (unsigned)min_rate, (unsigned)max_rate, chip, sample_rate);
    /* dout and din are -1 when absent. */
    const int32_t pins[] = {bclk, ws, dout >= 0 ? dout : 0, din >= 0 ? din : 0};
    for (int32_t pin : pins) {
        if (pin < 0 || pin >= static_cast<int32_t>(NUM_BANK0_GPIOS)) {
            return mik__result_err_named(ctx, "InvalidGpio", "GPIO %d does not exist on %s",
                                         static_cast<int>(pin), chip);
        }
    }
    if (ws != bclk + 1) {
        return mik__result_err_named(ctx, "InvalidGpio",
                                     "ws must be the GPIO after bclk on %s (bclk %d, ws %d)", chip,
                                     static_cast<int>(bclk), static_cast<int>(ws));
    }
    auto* s = mik_new<MIKI2sState>(ctx, "i2s state");
    if (!s) return JS_EXCEPTION;
    s->rt = MIK_GetRuntime(ctx);
    s->port = port;
    s->bits = bits;
    s->stereo = stereo;
    s->bclk = bclk;
    s->ws = ws;
    s->dout = dout;
    s->din = din;

    const int gpios[] = MIK__I2S_GPIOS(s);
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, countof(gpios), "I2s");
    if (!JS_IsUndefined(claim_failed)) {
        delete s;
        return claim_failed;
    }
    if (s_hw[port]) {
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
        delete s;
        return mik__i2s_init_failed(ctx, "the port is in use");
    }

    const char* why = mik__i2s_start(s, static_cast<uint32_t>(sample_rate),
                                     static_cast<int>(dma_frames), static_cast<int>(dma_buffers));
    if (!why && !mik__i2s_track(ctx, s)) why = "too many I2s instances";
    if (why) {
        mik__i2s_stop(s);
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
        delete s;
        return mik__i2s_init_failed(ctx, why);
    }
    s->active = true;

    JSValue obj = JS_NewObjectClass(ctx, mik_i2s_class_id);
    if (JS_IsException(obj)) {
        mik__i2s_untrack(ctx, s);
        mik__i2s_stop(s);
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
        delete s;
        return obj;
    }
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* Settle every queued TX write with ok(), as end() drops what was not yet
 * queued, and free retained tails. */
static void mik__i2s_drain_tx_on_stop(JSContext* ctx, MIKI2sState* s) {
    while (s->tx_count > 0) {
        MIKI2sTxChunk* c = &s->tx_queue[s->tx_head];
        if (MIK_IsPromisePending(ctx, &c->promise)) {
            JSValue ok = mik__result_ok_void(ctx);
            MIK_ResolvePromise(ctx, &c->promise, 1, &ok);
            MIK_ClearPromise(ctx, &c->promise);
        }
        js_free(ctx, c->data);
        c->data = nullptr;
        s->tx_head = (s->tx_head + 1) % MIK_I2S_TX_QUEUE_DEPTH;
        s->tx_count--;
    }
}

/* end() — stops the DMA and frees the port; calling it again does nothing */
static JSValue js_i2s_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2s_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (!s->active) return JS_UNDEFINED;

    mik__i2s_drain_tx_on_stop(ctx, s);
    mik__i2s_untrack(ctx, s);
    mik__i2s_stop(s);
    const int gpios[] = MIK__I2S_GPIOS(s);
    MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
    s->active = false;
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

/* ── TX write (async, bounded queue) ──────────────────────────────── */

/* Copy as much of the chunk into the ring as fits. A mono sample fills both
 * slots, so it takes two ring samples. */
static void mik__i2s_push(MIKI2sState* s, MIKI2sTxChunk* c) {
    MIKI2sHw* h = &s->hw;
    size_t sample = static_cast<size_t>(s->bits / 8);
    size_t per = s->stereo ? sample : 2 * sample; /* ring bytes per source sample */
    size_t head = h->head.load(std::memory_order_relaxed);
    size_t room = h->ring_bytes - mik__i2s_used(h, head, h->tail.load(std::memory_order_acquire));
    size_t at = head % h->ring_bytes;
    size_t n = 0;
    while (c->off < c->len && room - n >= per) {
        for (size_t copy = 0; copy < per; copy += sample) {
            memcpy(h->ring + at, c->data + c->off, sample);
            at += sample;
            if (at == h->ring_bytes) at = 0;
        }
        c->off += sample;
        n += per;
    }
    h->head.store(mik__i2s_advance(h, head, n), std::memory_order_release);
}

static JSValue js_i2s_write(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2s_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;

    size_t data_len, offset, elem_size, buf_len;
    uint8_t* data;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[0], &offset, &data_len, &elem_size);
    if (!JS_IsException(ab)) {
        data = JS_GetArrayBuffer(ctx, &buf_len, ab);
        JS_FreeValue(ctx, ab);
        if (!data) return JS_ThrowTypeError(ctx, "data must be a typed array");
        data += offset;
    } else {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return JS_ThrowTypeError(ctx, "data must be a typed array");
    }
    if (mik__i2s_ended(s, "write()")) return mik__i2s_resolved(ctx, mik__result_ok_void(ctx));
    if (s->dout < 0) return mik__i2s_resolved(ctx, mik__result_err_tag(ctx, "NoTxPin"));

    /* Int16Array↔16, Int32Array↔32; a Uint8Array is raw bytes. */
    size_t expected = s->bits / 8;
    if (elem_size != 1 && elem_size != expected)
        return mik__i2s_resolved(
            ctx, mik__result_err_named(ctx, "InvalidParam",
                                       "sample width %zu does not match bitsPerSample %d",
                                       elem_size * 8, s->bits));
    if (data_len % expected != 0)
        return mik__i2s_resolved(
            ctx, mik__result_err_named(ctx, "InvalidParam",
                                       "byte length %zu is not a whole number of %d-bit samples",
                                       data_len, s->bits));

    if (s->tx_count >= MIK_I2S_TX_QUEUE_DEPTH)
        return mik__i2s_resolved(ctx, mik__result_err_tag(ctx, "QueueFull"));

    auto* copy = static_cast<uint8_t*>(js_malloc(ctx, data_len ? data_len : 1));
    if (!copy)
        return mik__i2s_resolved(
            ctx, mik__result_err_named(ctx, "WriteFailed", "out of memory queueing %zu bytes",
                                       data_len));
    memcpy(copy, data, data_len);

    /* Staged, not counted: the push below may take all of it. */
    int idx = (s->tx_head + s->tx_count) % MIK_I2S_TX_QUEUE_DEPTH;
    MIKI2sTxChunk* c = &s->tx_queue[idx];
    c->data = copy;
    c->len = data_len;
    c->off = 0;
    c->promise.p = JS_UNDEFINED;
    c->promise.rfuncs[0] = JS_UNDEFINED;
    c->promise.rfuncs[1] = JS_UNDEFINED;

    /* Earlier writes go first. */
    if (s->tx_count == 0) mik__i2s_push(s, c);
    if (c->off >= c->len) {
        js_free(ctx, copy);
        c->data = nullptr;
        return mik__i2s_resolved(ctx, mik__result_ok_void(ctx));
    }
    s->tx_count++;
    return MIK_InitPromise(ctx, &c->promise);
}

/* ── Bulk capture (blocking) ──────────────────────────────────────── */

/* capture(frames, {gainBits?}) → Result<Int16Array, I2sError>: `frames` mono
 * samples, 24-in-32 converted to int16 with optional gain. Blocks the JS loop
 * for about frames/sampleRate. */
static JSValue js_i2s_capture(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2s_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    double frames_num;
    if (mik__to_number_arg(ctx, argv[0], "frames", &frames_num)) return JS_EXCEPTION;
    double gain = 0;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1])) return JS_ThrowTypeError(ctx, "options must be an object");
        if (mik__number_option(ctx, argv[1], "gainBits", false, &gain)) return JS_EXCEPTION;
    }
    if (mik__i2s_ended(s, "capture()")) {
        JSValueConst args[3] = {JS_NewInt32(ctx, 0), JS_UNDEFINED, JS_UNDEFINED};
        return mik__result_ok(ctx, JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_INT16));
    }
    if (s->din < 0) return mik__result_err_tag(ctx, "NoRxPin");
    if (s->bits != 32)
        return mik__result_err_named(ctx, "InvalidParam",
                                     "capture requires bitsPerSample 32, got %d", s->bits);
    if (s->stereo)
        return mik__result_err_named(ctx, "InvalidParam", "capture requires mono channels");

    JSValue invalid = mik__i2s_check_count(ctx, "frames", frames_num, 1 << 24);
    if (!JS_IsUndefined(invalid)) return invalid;
    size_t frames = static_cast<size_t>(frames_num);

    int gain_bits = gain >= 16 ? 16 : gain > 0 ? static_cast<int>(gain) : 0;
    int shift = 16 - gain_bits;

    auto* out = static_cast<int16_t*>(js_malloc(ctx, frames * sizeof(int16_t)));
    if (!out) return JS_ThrowOutOfMemory(ctx);

    MIKI2sHw* h = &s->hw;
    /* Live audio: drop what queued since the last read. ESP-IDF instead starts
     * with the newest DMA buffers it kept. */
    h->tail.store(h->head.load(std::memory_order_acquire), std::memory_order_release);
    const MIKPlatform* platform = MIK_GetPlatform();
    int64_t last_data_us = platform->get_boot_us();
    size_t got = 0;
    while (got < frames) {
        size_t tail = h->tail.load(std::memory_order_relaxed);
        size_t avail =
            mik__i2s_used(h, h->head.load(std::memory_order_acquire), tail) / sizeof(int32_t);
        if (avail == 0) {
            if (platform->get_boot_us() - last_data_us > MIK_I2S_READ_TIMEOUT_US) break;
            if (platform->feed_watchdog) platform->feed_watchdog();
            vTaskDelay(1);
            continue;
        }
        size_t at = tail % h->ring_bytes;
        size_t n = 0;
        for (; avail > 0 && got < frames; avail--) {
            int32_t v;
            memcpy(&v, h->ring + at, sizeof(v));
            at += sizeof(v);
            if (at == h->ring_bytes) at = 0;
            n += sizeof(v);
            v >>= shift;
            out[got++] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        h->tail.store(mik__i2s_advance(h, tail, n), std::memory_order_release);
        last_data_us = platform->get_boot_us();
    }
    if (got < frames) {
        js_free(ctx, out);
        return mik__result_err_named(ctx, "ReadFailed", "i2s capture failed: %s",
                                     "no data for 4 s");
    }

    JSValue samples =
        mik__i2s_new_samples(ctx, reinterpret_cast<uint8_t*>(out), frames * sizeof(int16_t));
    if (JS_IsException(samples)) return samples;
    return mik__result_ok(ctx, samples);
}

/* ── Prototype and module ─────────────────────────────────────────── */

static const JSCFunctionListEntry mik_i2s_proto_funcs[] = {
    MIK_CFUNC_DEF("end", 0, js_i2s_end),
    MIK_CFUNC_DEF("write", 1, js_i2s_write),
    MIK_CFUNC_DEF("capture", 1, js_i2s_capture),
};

static int mik__i2s_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "I2s", JS_NewCFunction(ctx, js_i2s, "I2s", 2));
    return 0;
}

static JSModuleDef* mik__i2s_init(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik__i2s_slot < 0) mik__i2s_slot = MIK_ReserveModuleSlot();

    auto* slot_data = static_cast<MIKI2sSlot*>(calloc(1, sizeof(MIKI2sSlot)));
    if (!slot_data) {
        mik__panic_oom(ctx, "i2s slot data");
        return nullptr;
    }
    mik__i2s_slot_data(mik_rt) = slot_data;

    JSRuntime* rt = JS_GetRuntime(ctx);
    MIK_NewClassID(rt, &mik_i2s_class_id);
    JS_NewClass(rt, mik_i2s_class_id, &mik_i2s_class);
    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, mik_i2s_proto_funcs, countof(mik_i2s_proto_funcs));
    JS_SetClassProto(ctx, mik_i2s_class_id, proto);

    JSModuleDef* m = JS_NewCModule(ctx, "mikro/i2s", mik__i2s_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "I2s");
    return m;
}

/* ── Event loop: move queued TX writes into the ring ──────────────── */

static void mik__i2s_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* slot = mik__i2s_slot_data(mik_rt);
    if (!slot) return;

    for (int i = 0; i < slot->count; i++) {
        MIKI2sState* s = slot->instances[i];
        if (!s || !s->active) continue;
        while (s->tx_count > 0) {
            MIKI2sTxChunk* c = &s->tx_queue[s->tx_head];
            mik__i2s_push(s, c);
            if (c->off < c->len) break; /* the ring is full for now */
            JSValue ok = mik__result_ok_void(ctx);
            MIK_ResolvePromise(ctx, &c->promise, 1, &ok);
            MIK_ClearPromise(ctx, &c->promise);
            js_free(ctx, c->data);
            c->data = nullptr;
            s->tx_head = (s->tx_head + 1) % MIK_I2S_TX_QUEUE_DEPTH;
            s->tx_count--;
        }
    }
}

static void mik__i2s_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* slot = mik__i2s_slot_data(mik_rt);
    if (!slot) return;

    for (int i = 0; i < slot->count; i++) {
        MIKI2sState* s = slot->instances[i];
        if (!s) continue;
        for (int j = 0; j < s->tx_count; j++) {
            MIKI2sTxChunk* c = &s->tx_queue[(s->tx_head + j) % MIK_I2S_TX_QUEUE_DEPTH];
            if (MIK_IsPromisePending(ctx, &c->promise)) MIK_FreePromise(ctx, &c->promise);
        }
    }

    free(slot);
    mik__i2s_slot_data(mik_rt) = nullptr;
}

MIK__REGISTER_PUBLIC_MODULE(i2s, "mikro/i2s", mik__i2s_init, mik__i2s_consume, mik__i2s_destroy)
