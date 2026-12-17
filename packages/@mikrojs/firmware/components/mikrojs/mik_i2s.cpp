#include <cmath>
#include <cstring>

#include "driver/i2s_std.h"
#include "esp_attr.h"
/* soc_caps.h has no I2S controller count in IDF 6.1; the HAL header does. */
#include "hal/i2s_ll.h"
#include "soc/soc_caps.h"
#if SOC_I2S_SUPPORTS_PDM_RX
#include "driver/i2s_pdm.h"
#endif
#include "mikrojs/mikrojs.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "mikrojs_esp32.h"

#define MIK_I2S_MAX_INSTANCES 2
#define MIK_I2S_TX_QUEUE_DEPTH 4
#define MIK_I2S_DEFAULT_DMA_FRAMES 240  /* ~5 ms @ 48 kHz; audio-tuned, not the UART default */
#define MIK_I2S_DEFAULT_DMA_BUFFERS 4

static JSClassID mik_i2s_class_id;
static int mik__i2s_slot = -1;

/* ── State ────────────────────────────────────────────────────────── */

/* One pending TX write: a copy of the not-yet-drained tail of a write() call,
 * plus the promise that resolves once the whole chunk reaches DMA. Owned copy
 * because the JS source array may be GC'd or mutated before we finish draining. */
struct MIKI2sTxChunk {
    uint8_t* data;       // js_malloc'd copy of the remaining bytes
    size_t len;          // total bytes in `data`
    size_t off;          // bytes already handed to DMA
    MIKPromise promise;  // resolved ok(void) when off == len
};

struct MIKI2sState {
    MIKRuntime* rt;  // owning runtime, so the finalizer can untrack without a JSContext
    int port;  // i2s_chan_config_t.id is a plain int in the new driver
    i2s_chan_handle_t tx_chan;  // null if RX-only
    i2s_chan_handle_t rx_chan;  // null if TX-only
    bool pdm;                   // PDM (RX-only) vs standard mode
    uint32_t sample_rate;
    int bits;       // 16 or 32
    bool stereo;    // stereo vs mono slot mode
    int bclk;       // std only
    int ws;         // std only
    int clk;        // pdm only
    int dout;       // -1 if no TX
    int din;        // -1 if no RX
    bool active;
    bool warned_after_end;

    /* TX bounded queue (ring buffer) */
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

/* Returns false if the loop consumer can't take another instance; the factory turns
 * that into an error so a tracked-but-undriven instance can't exist. */
static bool mik__i2s_track(JSContext* ctx, MIKI2sState* s) {
    auto* slot = mik__i2s_slot_data(MIK_GetRuntime(ctx));
    if (!slot) return false;
    if (slot->count >= MIK_I2S_MAX_INSTANCES) return false;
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
    return mik__result_err_named(ctx, "InvalidParam", "%s must be a whole number from 1 to %.0f, got %g",
                                 name, max, value);
}

/* Backing-store hook for the sample buffer: size 0 means free. A non-zero
 * size services ArrayBuffer.prototype.transfer(), which relocates even
 * non-resizable buffers. The buffer is js_malloc'd. */
static void* mik__i2s_buf_realloc(JSRuntime* rt, void* opaque, void* ptr, size_t size) {
    if (size == 0) {
        js_free_rt(rt, ptr);
        return nullptr;
    }
    return js_realloc_rt(rt, ptr, size);
}

/* write() returns Promise<Result>; settle synchronously for the immediate cases
 * (errors, fully-drained writes). Consumes `value`. */
static JSValue mik__i2s_resolved(JSContext* ctx, JSValue value) {
    return MIK_NewResolvedPromise(ctx, 1, &value);
}

/* Build an Int16Array that OWNS `data` (`bytes` must be a whole number of int16
 * samples). The typed array never shares its buffer with another chunk, so it is
 * safe to retain. */
static JSValue mik__i2s_new_samples(JSContext* ctx, uint8_t* data, size_t bytes) {
    JSValue ab = JS_NewArrayBuffer(ctx, data, bytes, 0, mik__i2s_buf_realloc, nullptr, false);
    if (JS_IsException(ab)) {
        js_free(ctx, data);
        return ab;
    }
    /* `new Int16Array(ab)`. The constructor reads argv[1] (offset) and argv[2]
     * (length) unconditionally; it does NOT honor argc, so all three must be
     * passed. A 1-element argv left it reading out-of-bounds stack as
     * offset/length and crashing. Undefined offset/length means "whole buffer". */
    JSValueConst args[3] = {ab, JS_UNDEFINED, JS_UNDEFINED};
    JSValue ta = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_INT16);
    JS_FreeValue(ctx, ab);  // the typed array holds its own ref to the buffer
    return ta;
}

static inline i2s_data_bit_width_t mik__i2s_bit_width(int bits) {
    return bits == 32 ? I2S_DATA_BIT_WIDTH_32BIT : I2S_DATA_BIT_WIDTH_16BIT;
}

static inline i2s_slot_mode_t mik__i2s_slot_mode(bool stereo) {
    return stereo ? I2S_SLOT_MODE_STEREO : I2S_SLOT_MODE_MONO;
}

/* ── Finalizer ────────────────────────────────────────────────────── */

/* Unused roles are -1, which the claim table ignores. */
#define MIK__I2S_GPIOS(s) {(s)->bclk, (s)->ws, (s)->clk, (s)->dout, (s)->din}

static void mik__i2s_finalizer(JSRuntime* rt, JSValue val) {
    auto* s = static_cast<MIKI2sState*>(JS_GetOpaque(val, mik_i2s_class_id));
    if (!s) return;
    if (s->active) {
        if (s->tx_chan) {
            i2s_channel_disable(s->tx_chan);
            i2s_del_channel(s->tx_chan);
        }
        if (s->rx_chan) {
            i2s_channel_disable(s->rx_chan);
            i2s_del_channel(s->rx_chan);
        }
        const int gpios[] = MIK__I2S_GPIOS(s);
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
    }
    for (int i = 0; i < s->tx_count; i++) {
        MIKI2sTxChunk* c = &s->tx_queue[(s->tx_head + i) % MIK_I2S_TX_QUEUE_DEPTH];
        js_free_rt(rt, c->data);
    }
    /* Untrack so the loop consumer never dereferences this freed state if the
     * instance is GC'd mid-run. At runtime teardown destroy() already cleared the
     * slot (it runs before finalizers), so the slot lookup returns null and this
     * is a no-op. */
    if (s->rt) mik__i2s_untrack_slot(mik__i2s_slot_data(s->rt), s);
    free(s);
}

static JSClassDef mik_i2s_class = {
    .class_name = "I2s",
    .finalizer = mik__i2s_finalizer,
};

/* ── Factory ──────────────────────────────────────────────────────── */

/* Deletes both channels (an enabled one is disabled first; the disable error
 * on a channel that was never enabled is ignored). */
static void mik__i2s_del_channels(MIKI2sState* s) {
    if (s->tx_chan) {
        i2s_channel_disable(s->tx_chan);
        i2s_del_channel(s->tx_chan);
        s->tx_chan = nullptr;
    }
    if (s->rx_chan) {
        i2s_channel_disable(s->rx_chan);
        i2s_del_channel(s->rx_chan);
        s->rx_chan = nullptr;
    }
}

/* I2S ISR: a DMA buffer went out. With a chunk queued, the loop consumer can
 * push the next piece now instead of at its wait's cap. */
static bool IRAM_ATTR mik__i2s_on_sent(i2s_chan_handle_t handle, i2s_event_data_t* event,
                                       void* user_ctx) {
    (void)handle;
    (void)event;
    if (static_cast<MIKI2sState*>(user_ctx)->tx_count > 0) MIK_WakeFromISR();
    return false;  // the wake yields itself
}

/* Creates, configures and enables the channels. */
static esp_err_t mik__i2s_start(MIKI2sState* s, uint32_t sample_rate, int dma_frames,
                                int dma_buffers) {
    bool want_tx = s->dout >= 0;
    bool want_rx = s->din >= 0;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(s->port, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = dma_buffers;
    chan_cfg.dma_frame_num = dma_frames;

    esp_err_t err = i2s_new_channel(&chan_cfg, want_tx ? &s->tx_chan : nullptr,
                                    want_rx ? &s->rx_chan : nullptr);
    if (err != ESP_OK) return err;

    i2s_data_bit_width_t width = mik__i2s_bit_width(s->bits);
    i2s_slot_mode_t slot_mode = mik__i2s_slot_mode(s->stereo);

    if (s->pdm) {
        /* PDM RX is chip-dependent. On targets without it the driver API isn't
         * even declared, so the whole block is compiled out and the factory fails
         * with a clear error rather than failing opaquely (or not compiling). */
#if SOC_I2S_SUPPORTS_PDM_RX
        i2s_pdm_rx_config_t cfg = {
            .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(sample_rate),
            .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(width, slot_mode),
            .gpio_cfg =
                {
                    .clk = static_cast<gpio_num_t>(s->clk),
                    .din = static_cast<gpio_num_t>(s->din),
                    .invert_flags = {.clk_inv = false},
                },
        };
        err = i2s_channel_init_pdm_rx_mode(s->rx_chan, &cfg);
        if (err != ESP_OK) return err;
#else
        return ESP_ERR_NOT_SUPPORTED;
#endif
    } else {
        i2s_std_config_t cfg = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(width, slot_mode),
            .gpio_cfg =
                {
                    .mclk = I2S_GPIO_UNUSED,
                    .bclk = static_cast<gpio_num_t>(s->bclk),
                    .ws = static_cast<gpio_num_t>(s->ws),
                    .dout = want_tx ? static_cast<gpio_num_t>(s->dout) : I2S_GPIO_UNUSED,
                    .din = want_rx ? static_cast<gpio_num_t>(s->din) : I2S_GPIO_UNUSED,
                    .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
                },
        };
        /* The Philips mono default is slot_mask = BOTH on every target except the
         * classic ESP32/S2, so mono would read both slots and garble a
         * single-channel mic. Force the left slot for mono: the one a mic with
         * SEL/LR tied to GND drives. */
        if (!s->stereo) cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
        if (s->tx_chan && (err = i2s_channel_init_std_mode(s->tx_chan, &cfg)) != ESP_OK)
            return err;
        if (s->rx_chan && (err = i2s_channel_init_std_mode(s->rx_chan, &cfg)) != ESP_OK)
            return err;
    }

    if (s->tx_chan) {
        i2s_event_callbacks_t cbs = {};
        cbs.on_sent = mik__i2s_on_sent;
        if ((err = i2s_channel_register_event_callback(s->tx_chan, &cbs, s)) != ESP_OK)
            return err;
    }
    if (s->tx_chan && (err = i2s_channel_enable(s->tx_chan)) != ESP_OK) return err;
    if (s->rx_chan && (err = i2s_channel_enable(s->rx_chan)) != ESP_OK) return err;
    return ESP_OK;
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
    /* Default stereo for std, mono for pdm. */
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
    /* Direction sanity. PDM here is RX-only. */
    if (pdm && din < 0) return JS_ThrowTypeError(ctx, "pdm mode requires a din pin");
    if (pdm && dout >= 0) return JS_ThrowTypeError(ctx, "pdm mode is receive-only (no dout)");
    if (dout < 0 && din < 0)
        return JS_ThrowTypeError(ctx, "I2s requires at least one of dout or din pins");

    const int max_port = I2S_LL_GET(INST_NUM) - 1;
    if (port < 0 || port > max_port) {
        if (max_port == 0)
            return mik__result_err_named(ctx, "InvalidParam", "port must be 0 on %s, got %d",
                                         CONFIG_IDF_TARGET, (int)port);
        return mik__result_err_named(ctx, "InvalidParam", "port must be 0 to %d on %s, got %d",
                                     max_port, CONFIG_IDF_TARGET, (int)port);
    }
    JSValue invalid = mik__i2s_check_count(ctx, "sampleRate", sample_rate, UINT32_MAX);
    if (JS_IsUndefined(invalid)) invalid = mik__i2s_check_count(ctx, "dmaFrames", dma_frames, 65535);
    if (JS_IsUndefined(invalid))
        invalid = mik__i2s_check_count(ctx, "dmaBuffers", dma_buffers, 64);
    if (!JS_IsUndefined(invalid)) return invalid;
    const MIKGpioCheck checks[] = {
        {(int)bclk, true}, {(int)ws, true}, {(int)clk, true}, {(int)dout, true}, {(int)din, false}};
    invalid = mik__gpio_check(ctx, checks, countof(checks));
    if (!JS_IsUndefined(invalid)) return invalid;

    auto* s = static_cast<MIKI2sState*>(calloc(1, sizeof(MIKI2sState)));
    if (!s) {
        return mik__panic_oom(ctx, "i2s state");
    }
    s->rt = MIK_GetRuntime(ctx);
    s->port = port;
    s->pdm = pdm;
    s->bits = bits;
    s->stereo = stereo;
    s->bclk = bclk;
    s->ws = ws;
    s->clk = clk;
    s->dout = dout;
    s->din = din;

    const int gpios[] = MIK__I2S_GPIOS(s);
    JSValue claim_failed = MIK_ClaimGpios(ctx, gpios, countof(gpios), "I2s");
    if (!JS_IsUndefined(claim_failed)) {
        free(s);
        return claim_failed;
    }

    esp_err_t err = mik__i2s_start(s, static_cast<uint32_t>(sample_rate),
                                   static_cast<int>(dma_frames), static_cast<int>(dma_buffers));
    /* More live instances than the loop consumer can drive. */
    if (err == ESP_OK && !mik__i2s_track(ctx, s)) err = ESP_ERR_NO_MEM;
    if (err != ESP_OK) {
        mik__i2s_del_channels(s);
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
        free(s);
        return mik__result_err_named(ctx, "ChannelInitFailed", "I2S init failed: %s",
                                     esp_err_to_name(err));
    }
    s->active = true;

    JSValue obj = JS_NewObjectClass(ctx, mik_i2s_class_id);
    if (JS_IsException(obj)) {
        mik__i2s_untrack(ctx, s);
        mik__i2s_del_channels(s);
        MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
        free(s);
        return obj;
    }
    JS_SetOpaque(obj, s);
    MIK_KeepHandle(ctx, obj);
    return mik__result_ok(ctx, obj);
}

/* Settle every queued TX write with ok(), as end() drops what was not yet
 * handed to DMA, and free retained tails. */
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

/* end() — stops the DMA and deletes the channels; calling it again does nothing */
static JSValue js_i2s_end(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2s_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (!s->active) return JS_UNDEFINED;

    mik__i2s_drain_tx_on_stop(ctx, s);
    mik__i2s_untrack(ctx, s);
    mik__i2s_del_channels(s);
    const int gpios[] = MIK__I2S_GPIOS(s);
    MIK_ReleaseGpios(gpios, countof(gpios), "I2s");
    s->active = false;
    MIK_DropHandle(ctx, this_val);
    return JS_UNDEFINED;
}

/* ── TX write (async, bounded queue) ──────────────────────────────── */

/* Push as much of `data[off..len]` to DMA as fits right now (timeout 0).
 * Returns ESP_OK on progress/no-fault, or the error of a genuine write fault. */
static esp_err_t mik__i2s_push(MIKI2sState* s, MIKI2sTxChunk* c) {
    size_t written = 0;
    esp_err_t err =
        i2s_channel_write(s->tx_chan, c->data + c->off, c->len - c->off, &written, 0);
    if (err == ESP_OK || err == ESP_ERR_TIMEOUT) {
        c->off += written;
        return ESP_OK;
    }
    return err;
}

static JSValue js_i2s_write(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    auto* s = mik__i2s_get(ctx, this_val);
    if (!s) return JS_EXCEPTION;

    /* Extract bytes + element width from the typed array. `data_len` is the view
     * length from JS_GetTypedArrayBuffer; JS_GetArrayBuffer reports the whole
     * backing buffer into a throwaway, so a subarray view isn't over-read. */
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
    if (!s->tx_chan) return mik__i2s_resolved(ctx, mik__result_err_tag(ctx, "NoTxPin"));

    /* Width validation: Int16Array↔16, Int32Array↔32. Uint8Array
     * (elem_size 1) is treated as raw bytes, the caller's responsibility. */
    size_t expected = s->bits / 8;
    if (elem_size != 1 && elem_size != expected)
        return mik__i2s_resolved(
            ctx, mik__result_err_named(ctx, "InvalidParam",
                                       "sample width %zu does not match bitsPerSample %d",
                                       elem_size * 8, s->bits));
    /* Reject partial frames (matters for a raw Uint8Array, where elem_size is 1). */
    if (data_len % expected != 0)
        return mik__i2s_resolved(
            ctx, mik__result_err_named(ctx, "InvalidParam",
                                       "byte length %zu is not a whole number of %d-bit samples",
                                       data_len, s->bits));

    if (s->tx_count >= MIK_I2S_TX_QUEUE_DEPTH)
        return mik__i2s_resolved(ctx, mik__result_err_tag(ctx, "QueueFull"));

    /* Copy the payload; the JS array may move/free before we finish draining.
     * On OOM resolve with err rather than throwing, so write() always settles to
     * a Result as its Promise<Result> type promises. */
    auto* copy = static_cast<uint8_t*>(js_malloc(ctx, data_len ? data_len : 1));
    if (!copy)
        return mik__i2s_resolved(
            ctx, mik__result_err_named(ctx, "WriteFailed", "out of memory queueing %zu bytes",
                                       data_len));
    memcpy(copy, data, data_len);

    /* Stage into the next free ring slot but DON'T count it yet: the immediate
     * timeout-0 push below may drain it fully. tx_count is bumped only if a tail
     * remains. Safe because i2s_channel_write(.., 0) can't re-enter JS and call
     * write() again. A future yielding write path would have to revisit this. */
    int idx = (s->tx_head + s->tx_count) % MIK_I2S_TX_QUEUE_DEPTH;
    MIKI2sTxChunk* c = &s->tx_queue[idx];
    c->data = copy;
    c->len = data_len;
    c->off = 0;
    c->promise.p = JS_UNDEFINED;
    c->promise.rfuncs[0] = JS_UNDEFINED;
    c->promise.rfuncs[1] = JS_UNDEFINED;

    /* Try to drain immediately; if it all fits, resolve synchronously. */
    esp_err_t push_err = mik__i2s_push(s, c);
    if (push_err != ESP_OK) {
        js_free(ctx, copy);
        c->data = nullptr;
        return mik__i2s_resolved(ctx, mik__result_err_named(ctx, "WriteFailed",
                                                            "I2S write failed: %s",
                                                            esp_err_to_name(push_err)));
    }
    if (c->off >= c->len) {
        js_free(ctx, copy);
        c->data = nullptr;
        return mik__i2s_resolved(ctx, mik__result_ok_void(ctx));
    }

    /* Tail remains: enqueue and resolve from the loop consumer. */
    s->tx_count++;
    return MIK_InitPromise(ctx, &c->promise);
}

/* ── Bulk capture (blocking, low-overhead) ────────────────────────── */

/* capture(frames, {gainBits?}) → Result<Int16Array, I2sError>. Reads exactly
 * `frames` mono samples, converts 24-in-32 → int16 (with optional gain) in C,
 * and returns one packed buffer, with no per-chunk JS allocation or async
 * machinery, so it can sustain high sample rates. BLOCKING: stalls the JS loop
 * for ~frames/sampleRate while it drains the DMA, so it's for dedicated
 * capture/stream loops, not general use. Reuses the running channel. */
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
        /* new Int16Array(0); the constructor reads all three args (see mik__i2s_new_samples). */
        JSValueConst args[3] = {JS_NewInt32(ctx, 0), JS_UNDEFINED, JS_UNDEFINED};
        return mik__result_ok(ctx, JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_INT16));
    }
    if (!s->rx_chan) return mik__result_err_tag(ctx, "NoRxPin");
    /* capture() reads int32 DMA samples and packs them to mono int16; the
     * conversion only makes sense for a 32-bit mono channel. Reject anything
     * else rather than silently misinterpreting the DMA bytes. */
    if (s->bits != 32)
        return mik__result_err_named(ctx, "InvalidParam",
                                     "capture requires bitsPerSample 32, got %d", s->bits);
    if (s->stereo)
        return mik__result_err_named(ctx, "InvalidParam", "capture requires mono channels");

    /* Bound it well below the size_t overflow of frames * sizeof(int16_t); any
     * value this large would exhaust the heap long before allocating anyway. */
    JSValue invalid = mik__i2s_check_count(ctx, "frames", frames_num, 1 << 24);
    if (!JS_IsUndefined(invalid)) return invalid;
    size_t frames = static_cast<size_t>(frames_num);

    /* Clamped to 0..16 before the cast, so NaN and Infinity cannot overflow it. */
    int gain_bits = gain >= 16 ? 16 : gain > 0 ? static_cast<int>(gain) : 0;
    int shift = 16 - gain_bits;

    auto* out = static_cast<int16_t*>(js_malloc(ctx, frames * sizeof(int16_t)));
    if (!out) return JS_ThrowOutOfMemory(ctx);

    int32_t buf[256];  // scratch for one read
    size_t got = 0;
    int timeouts = 0;
    esp_err_t err = ESP_OK;
    while (got < frames) {
        size_t want = frames - got;
        size_t chunk = want < countof(buf) ? want : countof(buf);
        size_t bytes_read = 0;
        esp_err_t r =
            i2s_channel_read(s->rx_chan, buf, chunk * sizeof(int32_t), &bytes_read, 200);  // ms
        if (r == ESP_ERR_TIMEOUT || r == ESP_ERR_INVALID_STATE) {
            if (++timeouts > 20) {  // ~4 s of nothing: treat as a dead mic
                err = r;
                break;
            }
            continue;
        }
        if (r != ESP_OK) {
            err = r;
            break;
        }
        timeouts = 0;
        size_t n = bytes_read / sizeof(int32_t);
        for (size_t i = 0; i < n && got < frames; i++) {
            int32_t v = buf[i] >> shift;
            out[got++] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }

    if (err != ESP_OK) {
        js_free(ctx, out);
        return mik__result_err_named(ctx, "ReadFailed", "i2s capture failed: %s",
                                     esp_err_to_name(err));
    }

    JSValue samples =
        mik__i2s_new_samples(ctx, reinterpret_cast<uint8_t*>(out), frames * sizeof(int16_t));
    if (JS_IsException(samples)) return samples;  // frees `out`
    return mik__result_ok(ctx, samples);
}

/* ── Prototype ────────────────────────────────────────────────────── */

static const JSCFunctionListEntry mik_i2s_proto_funcs[] = {
    MIK_CFUNC_DEF("end", 0, js_i2s_end),
    MIK_CFUNC_DEF("write", 1, js_i2s_write),
    MIK_CFUNC_DEF("capture", 1, js_i2s_capture),
};

/* ── Module init ──────────────────────────────────────────────────── */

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

/* ── Event loop: drain queued TX writes ───────────────────────────── */

void mik__i2s_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    auto* slot = mik__i2s_slot_data(mik_rt);
    if (!slot) return;

    for (int i = 0; i < slot->count; i++) {
        MIKI2sState* s = slot->instances[i];
        if (!s || !s->active) continue;

        /* Drain TX queue head(s) into DMA as space frees up. */
        while (s->tx_count > 0) {
            MIKI2sTxChunk* c = &s->tx_queue[s->tx_head];
            esp_err_t push_err = mik__i2s_push(s, c);
            if (push_err != ESP_OK) {
                /* Fault: settle this chunk and every later queued chunk with
                 * WriteFailed rather than silently continuing. */
                while (s->tx_count > 0) {
                    MIKI2sTxChunk* f = &s->tx_queue[s->tx_head];
                    if (MIK_IsPromisePending(ctx, &f->promise)) {
                        JSValue e = mik__result_err_named(ctx, "WriteFailed",
                                                          "I2S write failed: %s",
                                                          esp_err_to_name(push_err));
                        MIK_ResolvePromise(ctx, &f->promise, 1, &e);
                        MIK_ClearPromise(ctx, &f->promise);
                    }
                    js_free(ctx, f->data);
                    f->data = nullptr;
                    s->tx_head = (s->tx_head + 1) % MIK_I2S_TX_QUEUE_DEPTH;
                    s->tx_count--;
                }
                break;
            }
            if (c->off < c->len) break;  // DMA full for now; resume next tick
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

void mik__i2s_destroy(JSContext* ctx) {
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
