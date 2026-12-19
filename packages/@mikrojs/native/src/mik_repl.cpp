#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <nanocbor/nanocbor.h>

#include "mikrojs/cutils_wrap.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "mikrojs/value.h"

static const char* TAG = "mik_repl";

/* ── REPL state ──────────────────────────────────────────────────── */

static bool repl_active = false;
static bool repl_evaluating = false;  /* true during eval */
static JSContext* repl_ctx = nullptr;
static MIKRuntime* repl_mik_rt = nullptr;
static int show_depth = 2;
static bool show_hidden = false;

/* ── Protocol mode state ─────────────────────────────────────────── */

static bool repl_protocol_mode = false;
static bool repl_paused = false;
static bool repl_async_skipped = false;  /* set when eval bails on paused async */
static MIKReplTransport* repl_transport = nullptr;
/* Sized to hold the base map plus a maximum-length npm package name as the
 * `fw` identity (214 chars), with room to spare for a typical `[rev, name]`
 * pair, or a typical map with about ten package native modules (~30 bytes
 * each). A max-length identity combined with a near-max device name can still
 * exceed this; refresh_ready then drops the name (never the identity). */
static uint8_t ready_buf[512];
static size_t ready_len = 0;

/* Memory left for the app, captured once from the boot path (see
 * MIK_CaptureBootMemory) before the entry is evaluated, so these describe the
 * floor the app is handed rather than whatever is left whenever a client
 * happens to connect. Reported on MSG_READY so reading them is a read, not a
 * deploy. */
static bool boot_mem_captured = false;
static uint32_t boot_heap_free = 0;
static uint32_t boot_system_free = 0;
/* The reserve that produced `mem_limit`, reported alongside the figures so the
 * host can tell a config change apart from a firmware regression — and can spot
 * a device still running a config older than the one in the project. */
static uint32_t boot_mem_reserved = 0;

/* Transient flag: set by MIK_ProtocolExit to break the current ServeLoop
 * without closing the session. Distinct from repl_active (which signals
 * "session open"). Cleared at the top of each ServeLoop call. */
static bool s_exit_serve_loop = false;
/* Set by MIK_ProtocolStop: the session is ending, so every serve loop left in
 * it returns at once. Cleared when a session opens or closes. */
static bool s_stop_session = false;
/* MIK_ProtocolServeUntilHello: end the serve loop at the host's hello, which
 * clears the flag, or at the deadline (boot µs, 0 = none). */
static bool s_exit_on_hello = false;
static int64_t s_hello_deadline_us = 0;
/* Set while waiting for a frame header, the only place the deadline applies. */
static bool s_reading_header = false;

bool mik__repl_is_protocol_mode(void) {
    return repl_protocol_mode && repl_active;
}

/* Longest sleep between passes: a backstop against a producer that forgot
 * MIK_Wake, not a poll period. */
static constexpr int64_t LOOP_WAIT_CAP_US = 100 * 1000;

/* Sleep until the next deadline, a wake, or the cap. Work due now yields
 * instead; a paused or absent runtime waits for the cap (console RX wakes it). */
static void repl_wait_for_work(void) {
    const MIKPlatform* platform = MIK_GetPlatform();
    int64_t wake_us = LOOP_WAIT_CAP_US;
    if (repl_mik_rt && !repl_paused) {
        wake_us = mik__next_wake_us(repl_mik_rt);
        if (wake_us == 0) {
            platform->yield();
            return;
        }
        if (wake_us < 0 || wake_us > LOOP_WAIT_CAP_US) wake_us = LOOP_WAIT_CAP_US;
    }
    /* MIK_ProtocolServeUntilHello's deadline ends the wait too. Once it has
     * passed, a frame or eval still in progress keeps the normal wait. */
    if (s_hello_deadline_us != 0) {
        int64_t left = s_hello_deadline_us - platform->get_boot_us();
        if (left > 0 && left < wake_us) wake_us = left;
    }
    if (platform->wait) {
        platform->wait(wake_us);
    } else {
        platform->yield();
    }
}

/* ── TLV frame helpers ───────────────────────────────────────────── */

/* Plain bool, not atomic — relies on the assumption that mik__proto_send
 * is only ever called from the REPL serve task, which is the same task
 * that drives mik__console_write (since console_write is invoked by the
 * runtime's stdout/stderr hooks during JS execution, and JS runs on the
 * serve task). If a future feature introduces another task that calls
 * mik__console_write directly (e.g. a watchdog or a sensor task that
 * writes to console), its writes during a proto_send window will be
 * dropped by the file-log tap. Revisit (task-local storage, or move the
 * suppression into mik__console_write itself) if that happens. */
bool mik__proto_send_in_progress = false;

static MIKLogEmitFn s_log_emit_tap = nullptr;

void mik__set_log_emit_tap(MIKLogEmitFn fn) {
    s_log_emit_tap = fn;
}

/* Send a TLV-framed message: [ type: uint8 ] [ length: uint32_le ] [ payload ] */
void mik__proto_send(MIKReplTransport* transport, uint8_t type, const void* data,
                     size_t len) {
    uint8_t header[MIK_PROTO_HEADER_SIZE];
    header[0] = type;
    header[1] = (uint8_t)(len & 0xFF);
    header[2] = (uint8_t)((len >> 8) & 0xFF);
    header[3] = (uint8_t)((len >> 16) & 0xFF);
    header[4] = (uint8_t)((len >> 24) & 0xFF);
    mik__proto_send_in_progress = true;
    transport->write(header, MIK_PROTO_HEADER_SIZE, transport->ctx);
    if (len > 0 && data) {
        transport->write(data, len, transport->ctx);
    }
    mik__proto_send_in_progress = false;
}

void mik__proto_send_ok(MIKReplTransport* transport) {
    mik__proto_send(transport, MIK_MSG_OK, nullptr, 0);
}

void mik__proto_send_err(MIKReplTransport* transport, const char* msg) {
    mik__proto_send(transport, MIK_MSG_ERR, msg, strlen(msg));
}

/* Public wrapper used by mik_console.cpp and mik_stdio.cpp. Pre-frame
 * tap fires before the TLV bytes go on the wire, so the file logger
 * sees clean body text rather than [type][len][body]. */
void mik__repl_proto_send_output(uint8_t msg_type, const void* data, size_t len) {
    if (repl_transport) {
        MIKLogEmitFn tap = s_log_emit_tap;
        if (tap) tap(msg_type, data, len);
        mik__proto_send(repl_transport, msg_type, data, len);
    }
}

/* Read exactly n bytes from transport, blocking with event loop pumping.
 * Returns false on transport EOF/error, when MIK_ProtocolExit() is
 * signalled from inside the pump (the supervisor's mechanism for ending
 * a test-file's serve loop after __testFileDone fires), or when MIK_Loop
 * reports the attached runtime has halted without a panic grace window
 * (e.g. an unhandled rejection in a test that crashed mid-execution). */
bool mik__proto_read_exact(MIKReplTransport* transport, void* buf, size_t n) {
    uint8_t* p = static_cast<uint8_t*>(buf);
    size_t total = 0;
    while (total < n) {
        int r = transport->read(p + total, n - total, transport->ctx);
        if (r > 0) {
            total += r;
        } else if (r == 0 || (r < 0 && errno != EAGAIN)) {
            return false;
        } else {
            if (repl_mik_rt && !repl_paused) {
                /* A panic arms restart_at_us and MIK_Loop takes the action
                 * itself at the deadline, so keep serving (--recover). Only
                 * a plain stop (test supervisor) ends the serve loop. */
                if (MIK_Loop(repl_mik_rt) != 0 && repl_mik_rt->restart_at_us == 0) {
                    s_exit_serve_loop = true;
                    return false;
                }
            }
            /* Microtasks drain inside MIK_Loop, so none run while paused or
             * while a panic-restart is pending. */
            /* A pumped job (e.g. the test runtime's __testFileDone) may
             * have signalled exit. Bail before sleeping again. */
            if (s_exit_serve_loop) return false;
            /* Only between frames, so a partial frame is never abandoned. */
            if (s_reading_header && total == 0 && s_hello_deadline_us != 0 &&
                MIK_GetPlatform()->get_boot_us() >= s_hello_deadline_us) {
                s_exit_serve_loop = true;
                return false;
            }
            repl_wait_for_work();
        }
    }
    return true;
}

/* Discard n bytes from transport. */
bool mik__proto_drain(MIKReplTransport* transport, size_t n) {
    uint8_t buf[256];
    while (n > 0) {
        size_t chunk = n > sizeof(buf) ? sizeof(buf) : n;
        if (!mik__proto_read_exact(transport, buf, chunk)) return false;
        n -= chunk;
    }
    return true;
}

/* Read only the 5-byte TLV header. Returns false on EOF/error. */
static bool proto_read_header(MIKReplTransport* transport, uint8_t* out_type,
                              uint32_t* out_payload_len) {
    uint8_t header[MIK_PROTO_HEADER_SIZE];
    s_reading_header = true;
    bool ok = mik__proto_read_exact(transport, header, MIK_PROTO_HEADER_SIZE);
    s_reading_header = false;
    if (!ok) {
        return false;
    }
    *out_type = header[0];
    *out_payload_len = (uint32_t)header[1] | ((uint32_t)header[2] << 8) |
                       ((uint32_t)header[3] << 16) | ((uint32_t)header[4] << 24);
    return true;
}

/* Read payload into a std::string (for small payloads like REPL commands). */
static bool proto_read_payload(MIKReplTransport* transport, uint32_t len,
                               std::string& out) {
    out.resize(len);
    if (len == 0) return true;
    return mik__proto_read_exact(transport, out.data(), len);
}


/* ── Const/let rewriting ─────────────────────────────────────────── */

/* Rewrite top-level const/let to var so re-declarations don't error */
static std::string repl_rewrite_const_let(const char* code) {
    std::string result;
    const char* p = code;
    bool at_line_start = true;

    while (*p) {
        if (at_line_start) {
            const char* start = p;
            while (*p == ' ' || *p == '\t') p++;

            if (strncmp(p, "const ", 6) == 0) {
                result.append(start, p - start);
                result.append("var ");
                p += 6;
                at_line_start = false;
                continue;
            }
            if (strncmp(p, "let ", 4) == 0) {
                result.append(start, p - start);
                result.append("var ");
                p += 4;
                at_line_start = false;
                continue;
            }
            p = start;
        }

        if (*p == '\n') {
            at_line_start = true;
        } else {
            at_line_start = false;
        }
        result.push_back(*p++);
    }
    return result;
}

/* ── Wrap object literals ────────────────────────────────────────── */

/* If the expression starts with '{' (ignoring whitespace), wrap in parens
 * to disambiguate from a block statement. */
static std::string repl_maybe_wrap_object(const std::string& code) {
    const char* p = code.c_str();
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p == '{') {
        return "(" + code + ")";
    }
    return code;
}

/* ── Eval and pump loop ──────────────────────────────────────────── */

/* Evaluate an expression, pump the event loop if it returns a promise,
 * and return the result. Caller must JS_FreeValue the return value. */
static JSValue repl_eval_and_pump(JSContext* ctx, const char* code, size_t len) {
    JSValue result = JS_Eval(ctx, code, len, "<repl>",
                             JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_ASYNC |
                                 JS_EVAL_FLAG_BACKTRACE_BARRIER);

    if (JS_IsException(result)) {
        return result;
    }

    if (!JS_IsPromise(result)) {
        return result;
    }

    for (;;) {
        JSPromiseStateEnum state = JS_PromiseState(ctx, result);
        if (state == JS_PROMISE_FULFILLED) {
            MIKValue pr(ctx, JS_PromiseResult(ctx, result));
            JS_FreeValue(ctx, result);
            if (JS_IsObject(pr.get())) {
                return JS_GetPropertyStr(ctx, pr.get(), "value");
            }
            return pr.release();
        }
        if (state == JS_PROMISE_REJECTED) {
            /* This promise's rejection is about to be reported via the throw
             * path below; mark it handled so the end-of-turn flush doesn't
             * report it a second time. */
            JS_PromiseMarkAsHandled(ctx, result);
            JSValue reason = JS_PromiseResult(ctx, result);
            JS_FreeValue(ctx, result);
            JS_Throw(ctx, reason);
            return JS_EXCEPTION;
        }

        if (repl_paused) {
            repl_async_skipped = true;
            JS_FreeValue(ctx, result);
            return JS_UNDEFINED;
        }

        MIK_Loop(repl_mik_rt);
        /* The pass may have settled it (a job or a due timer): report now. */
        if (JS_PromiseState(ctx, result) == JS_PROMISE_PENDING) repl_wait_for_work();
    }
}

/* Emit eval duration (since t0) as a PROMPT message; the CLI renders it on the
 * result line when timing display is enabled. */
static void repl_send_timing(MIKReplTransport* transport, int64_t t0) {
    int64_t elapsed = MIK_GetPlatform()->get_boot_us() - t0;
    char timing[32];
    int tlen = snprintf(timing, sizeof(timing), "%.1fms", (double)elapsed / 1000.0);
    mik__proto_send(transport, MIK_MSG_PROMPT, timing, tlen);
}

/* ── Tab completion ──────────────────────────────────────────────── */

static constexpr int MAX_COMPLETIONS = 32;
static constexpr int MAX_COMPLETION_LEN = 128;

/* Scratch space for a single completion call. Lives on the caller's stack
 * (4 KB) so we don't pay for it in .bss — tab completion is synchronous and
 * rare, and the main task has 24 KB of stack to spare. */
struct CompletionBuf {
    char bufs[MAX_COMPLETIONS][MAX_COMPLETION_LEN];
    int count;
};

static void add_completion(CompletionBuf& cb, const char* str) {
    if (cb.count >= MAX_COMPLETIONS) return;
    strncpy(cb.bufs[cb.count], str, MAX_COMPLETION_LEN - 1);
    cb.bufs[cb.count][MAX_COMPLETION_LEN - 1] = '\0';
    cb.count++;
}

/* Walk prototype chains to collect property names for tab completion. */
static void completion_callback(CompletionBuf& cb, int argc, const char* const* argv) {
    cb.count = 0;

    if (!repl_ctx || argc == 0) return;

    const char* last_token = argv[argc - 1];

    /* Check for directive completion */
    if (argc == 1 && last_token[0] == '/') {
        static const char* directives[] = {"/help",   "/mem",    "/gc",   "/exit",
                                           "/ls",     "/cat",    "/rm",   "/depth",
                                           "/hidden", "/df",     "/du",   "/pause",
                                           "/resume", "/info"};
        size_t tok_len = strlen(last_token);
        for (size_t i = 0; i < countof(directives); i++) {
            if (strncmp(directives[i], last_token, tok_len) == 0) {
                add_completion(cb, directives[i]);
            }
        }
        return;
    }

    /* Find the last "word" boundary within the token (after operators) */
    const char* word_start = last_token + strlen(last_token);
    while (word_start > last_token) {
        char c = *(word_start - 1);
        if (c == '(' || c == '[' || c == '{' || c == ',' || c == ';' || c == '!' || c == '=' ||
            c == '+' || c == '-' || c == '*' || c == '/' || c == '%' || c == '|' || c == '&' ||
            c == '<' || c == '>' || c == '~' || c == '^' || c == '?') {
            break;
        }
        word_start--;
    }

    /* Split "obj.prop.sub" into object part and partial property */
    std::string word(word_start, last_token + strlen(last_token));
    if (word.empty()) return;

    std::string obj_part;
    std::string prop_prefix;
    size_t last_dot = word.rfind('.');
    if (last_dot != std::string::npos) {
        obj_part = word.substr(0, last_dot);
        prop_prefix = word.substr(last_dot + 1);
    } else {
        /* Complete on globalThis properties */
        obj_part = "globalThis";
        prop_prefix = word;
    }

    /* Evaluate the object part to get a JSValue */
    MIKValue obj(repl_ctx, JS_Eval(repl_ctx, obj_part.c_str(), obj_part.size(), "<completion>",
                                   JS_EVAL_TYPE_GLOBAL));
    if (JS_IsException(obj.get())) {
        JS_FreeValue(repl_ctx, JS_GetException(repl_ctx));
        return;
    }

    /* Build prefix: everything in the token before the word we're completing */
    std::string token_prefix(last_token, word_start);

    /* Walk the prototype chain and collect matching property names */
    JSValue cur = JS_DupValue(repl_ctx, obj.get());

    for (int depth = 0; depth < 10 && JS_IsObject(cur); depth++) {
        JSPropertyEnum* ptab = nullptr;
        uint32_t plen = 0;

        if (JS_GetOwnPropertyNames(repl_ctx, &ptab, &plen, cur,
                                   JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) == 0) {
            for (uint32_t i = 0; i < plen; i++) {
                const char* name = JS_AtomToCString(repl_ctx, ptab[i].atom);
                if (name) {
                    if (prop_prefix.empty() ||
                        strncmp(name, prop_prefix.c_str(), prop_prefix.size()) == 0) {
                        std::string completion;
                        if (last_dot != std::string::npos) {
                            completion = token_prefix + obj_part + "." + name;
                        } else {
                            completion = token_prefix + name;
                        }
                        add_completion(cb, completion.c_str());
                    }
                    JS_FreeCString(repl_ctx, name);
                }
                JS_FreeAtom(repl_ctx, ptab[i].atom);
            }
            js_free(repl_ctx, ptab);
        }

        JSValue proto = JS_GetPrototype(repl_ctx, cur);
        JS_FreeValue(repl_ctx, cur);
        cur = proto;
    }
    JS_FreeValue(repl_ctx, cur);
}

/* ── Directives ──────────────────────────────────────────────────── */

/* snprintf-append helper for directive output buffer */
__attribute__((format(printf, 2, 3)))
static void dir_printf(std::string& out, const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n > 0) {
        out.append(buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
    }
}

/* Returns true if the line was handled as a directive.
 * Output is written to `out`. */
static bool handle_directive_impl(JSContext* ctx, const char* line, std::string& out) {
    const MIKPlatform* platform = MIK_GetPlatform();

    if (line[0] != '/') return false;

    if (strcmp(line, "/help") == 0) {
        out.append(
            "/help      Show this help\n"
            "/mem       Show heap memory usage\n"
            "/gc        Run garbage collector\n"
            "/depth N   Set object inspection depth (default 2)\n"
            "/hidden    Toggle hidden property display\n"
            "/pause     Pause app (suspend timers/callbacks)\n"
            "/resume    Resume app\n"
            "/ls [DIR]  List directory contents\n"
            "/cat FILE  Print file contents\n"
            "/rm FILE   Remove a file\n"
            "/info      Show device and runtime info\n"
            "/df        Show filesystem free/total space\n"
            "/du [PATH] Show disk usage for path\n"
            "/exit      Exit REPL\n");
        return true;
    }

    if (strcmp(line, "/info") == 0) {
        /* Device info from transport (set by platform) */
        if (repl_transport && repl_transport->chip_name) {
            dir_printf(out, "Chip: %s\n", repl_transport->chip_name);
        }
        dir_printf(out, "Device ID: %s\n", MIK_GetPlatform()->get_device_id());

        /* Runtime uptime */
        int64_t uptime_us = platform->get_boot_us();
        double uptime_s = (double)uptime_us / 1000000.0;
        if (uptime_s < 60) {
            dir_printf(out, "Uptime: %.1fs\n", uptime_s);
        } else if (uptime_s < 3600) {
            dir_printf(out, "Uptime: %.1fm\n", uptime_s / 60.0);
        } else {
            dir_printf(out, "Uptime: %.1fh\n", uptime_s / 3600.0);
        }

        /* JS heap */
        JSMemoryUsage mem;
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mem);
        long limit = mem.malloc_limit > 0 ? (long)mem.malloc_limit : (long)mem.malloc_size;
        dir_printf(out, "JS heap: %ld / %ld bytes (%.1f%% used)\n", (long)mem.malloc_size, limit,
                   limit > 0 ? (double)mem.malloc_size / (double)limit * 100.0 : 0.0);

        /* System memory */
        size_t free_mem = platform->get_free_system_mem();
        size_t total_mem =
            platform->get_total_system_mem ? platform->get_total_system_mem() : 0;
        if (total_mem > 0) {
            size_t used_mem = total_mem > free_mem ? total_mem - free_mem : 0;
            dir_printf(out, "System heap: %lu / %lu bytes (%.1f%% used)\n",
                       (unsigned long)used_mem, (unsigned long)total_mem,
                       (double)used_mem / (double)total_mem * 100.0);
        } else if (free_mem > 0) {
            dir_printf(out, "System heap: %lu free\n", (unsigned long)free_mem);
        }

        /* Filesystem */
        size_t fs_total = 0, fs_used = 0;
        if (platform->get_fs_info("user", &fs_total, &fs_used)) {
            dir_printf(out, "Filesystem: %u / %u bytes (%.1f%% used)\n", (unsigned)fs_used,
                       (unsigned)fs_total,
                       fs_total > 0 ? (double)fs_used / (double)fs_total * 100.0 : 0.0);
        }

        return true;
    }

    if (strcmp(line, "/mem") == 0) {
        JSMemoryUsage mem;
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mem);
        size_t free_mem = platform->get_free_system_mem();
        size_t min_free = platform->get_min_free_system_mem();
        size_t total_mem = platform->get_total_system_mem();
        // JS allocations fail on whichever ceiling we hit first: QuickJS's
        // self-imposed malloc_limit (configured via mikro.config.ts
        // `memReserved`) or the actual system heap. Report the tighter of
        // the two so the number matches what you can actually spend.
        long qjs_free = mem.malloc_limit > 0
                            ? (long)mem.malloc_limit - (long)mem.malloc_size
                            : -1;
        long available = qjs_free;
        if (free_mem > 0 && (available < 0 || (long)free_mem < available)) {
            available = (long)free_mem;
        }
        if (available >= 0) {
            dir_printf(out, "Available: %.1f KB\n\n", available / 1024.0);
        }
        dir_printf(out, "Usage:\n");
        if (mem.malloc_limit > 0) {
            double pct = (double)mem.malloc_size / (double)mem.malloc_limit * 100.0;
            dir_printf(out, "  QuickJS: %5.1f / %5.1f KB used   (%.0f%%)\n",
                       mem.malloc_size / 1024.0, mem.malloc_limit / 1024.0, pct);
        } else {
            dir_printf(out, "  QuickJS: %.1f KB used (no limit)\n", mem.malloc_size / 1024.0);
        }
        if (free_mem > 0 && total_mem > 0) {
            size_t used_mem = total_mem - free_mem;
            size_t peak_used = total_mem - min_free;
            double pct = (double)used_mem / (double)total_mem * 100.0;
            double peak_pct = (double)peak_used / (double)total_mem * 100.0;
            dir_printf(out, "  System:  %5.1f / %5.1f KB used   (%.0f%%, peak %.0f%%)\n",
                       used_mem / 1024.0, total_mem / 1024.0, pct, peak_pct);
        } else if (free_mem > 0) {
            dir_printf(out, "  System:  %.1f KB free (min seen: %.1f KB)\n", free_mem / 1024.0,
                       min_free / 1024.0);
        }
        // Reserved is the chunk of system heap intentionally kept out of
        // QuickJS's reach via `memReserved` in mikro.config.ts, so native
        // subsystems (WiFi/lwIP/TLS/HTTP) have room to breathe. Showing it
        // makes the QuickJS limit explainable: limit ≈ free_heap_at_init −
        // reserved.
        MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
        if (mik_rt != NULL && mik_rt->config.mem_reserved > 0) {
            dir_printf(out, "  Reserved: %.1f KB (memReserved for native subsystems)\n",
                       mik_rt->config.mem_reserved / 1024.0);
        }
        return true;
    }

    if (strcmp(line, "/gc") == 0) {
        JSMemoryUsage before;
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &before);
        JS_RunGC(JS_GetRuntime(ctx));
        JSMemoryUsage after;
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &after);
        long freed = (long)before.malloc_size - (long)after.malloc_size;
        dir_printf(out, "GC collected %ld bytes (%ld -> %ld)\n", freed,
                   (long)before.malloc_size, (long)after.malloc_size);
        return true;
    }

    if (strncmp(line, "/depth", 6) == 0) {
        const char* arg = line + 6;
        while (*arg == ' ') arg++;
        if (*arg) {
            int d = atoi(arg);
            if (d >= 0) {
                show_depth = d;
                dir_printf(out, "Depth set to %d\n", show_depth);
            }
        } else {
            dir_printf(out, "Current depth: %d\n", show_depth);
        }
        return true;
    }

    if (strcmp(line, "/hidden") == 0) {
        show_hidden = !show_hidden;
        dir_printf(out, "Show hidden properties: %s\n", show_hidden ? "on" : "off");
        return true;
    }

    if (strcmp(line, "/pause") == 0) {
        if (repl_paused) {
            out.append("App is already paused\n");
        } else {
            repl_paused = true;
            mik__watchdog_pause_begin(repl_mik_rt);
            out.append("App paused (timers, callbacks suspended). Use /resume to continue.\n");
        }
        return true;
    }

    if (strcmp(line, "/resume") == 0) {
        if (!repl_paused) {
            out.append("App is not paused\n");
        } else {
            repl_paused = false;
            mik__watchdog_pause_end(repl_mik_rt);
            out.append("App resumed\n");
        }
        return true;
    }

    if (strcmp(line, "/df") == 0) {
        size_t total = 0, used = 0;
        if (platform->get_fs_info("user", &total, &used)) {
            size_t free_bytes = total - used;
            dir_printf(out, "Filesystem: %u / %u bytes used (%.1f%%), %u bytes free\n",
                       (unsigned)used, (unsigned)total,
                       total > 0 ? (double)used / (double)total * 100.0 : 0.0,
                       (unsigned)free_bytes);
        } else {
            const char* root = repl_mik_rt->fs_root ? repl_mik_rt->fs_root
                                                     : repl_mik_rt->fs_base_path;
            if (root) {
                size_t fs_used = mik__fs_dir_usage(root);
                size_t fs_total = repl_mik_rt->fs_limit > 0 ? repl_mik_rt->fs_limit : fs_used;
                size_t fs_free = fs_total > fs_used ? fs_total - fs_used : 0;
                dir_printf(out, "Filesystem: %lu / %lu bytes used (%.1f%%), %lu bytes free\n",
                           (unsigned long)fs_used, (unsigned long)fs_total,
                           fs_total > 0 ? (double)fs_used / (double)fs_total * 100.0 : 0.0,
                           (unsigned long)fs_free);
            } else {
                dir_printf(out, "Cannot get filesystem info\n");
            }
        }
        return true;
    }

    if (strncmp(line, "/du", 3) == 0 && (line[3] == '\0' || line[3] == ' ')) {
        const char* arg = line + 3;
        while (*arg == ' ') arg++;

        /* Default to root "/" if no arg */
        char dirname[PATH_MAX];
        if (arg[0] == '\0') {
            snprintf(dirname, sizeof(dirname), "/");
        } else if (arg[0] != '/') {
            snprintf(dirname, sizeof(dirname), "/%s", arg);
        } else {
            snprintf(dirname, sizeof(dirname), "%s", arg);
        }

        char path[PATH_MAX];
        if (mik__resolve_fs_root(repl_ctx, dirname, path, sizeof(path)) < 0) {
            dir_printf(out, "Permission denied: '%s'\n", arg[0] ? arg : "/");
            return true;
        }

        /* Stat single file or recurse directory */
        struct stat st;
        if (stat(path, &st) != 0) {
            dir_printf(out, "Cannot stat '%s': %s\n", arg[0] ? arg : "/", strerror(errno));
            return true;
        }

        if (!S_ISDIR(st.st_mode)) {
            dir_printf(out, "  %ld\t%s\n", (long)st.st_size, dirname);
            return true;
        }

        /* Recursive directory walk */
        long dir_total = 0;
        DIR* dir = opendir(path);
        if (!dir) {
            dir_printf(out, "Cannot open '%s': %s\n", arg[0] ? arg : "/", strerror(errno));
            return true;
        }
        const char* trailing = (dirname[strlen(dirname) - 1] == '/') ? "" : "/";
        struct dirent* entry;
        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            char child_path[PATH_MAX];
            snprintf(child_path, sizeof(child_path), "%s/%s", path, entry->d_name);
            struct stat child_st;
            if (stat(child_path, &child_st) == 0 && S_ISREG(child_st.st_mode)) {
                dir_printf(out, "  %ld\t%s%s%s\n", (long)child_st.st_size, dirname, trailing,
                           entry->d_name);
                dir_total += child_st.st_size;
            }
        }
        closedir(dir);
        dir_printf(out, "  %ld\ttotal\n", dir_total);
        return true;
    }

    if (strncmp(line, "/cat", 4) == 0 && (line[4] == '\0' || line[4] == ' ')) {
        const char* arg = line + 4;
        while (*arg == ' ') arg++;

        if (*arg == '\0') {
            out.append("Usage: /cat FILE\n");
            return true;
        }

        /* Ensure path starts with / for resolve */
        char filename[PATH_MAX];
        if (arg[0] != '/') {
            snprintf(filename, sizeof(filename), "/%s", arg);
        } else {
            snprintf(filename, sizeof(filename), "%s", arg);
        }

        char path[PATH_MAX];
        if (mik__resolve_fs_root(repl_ctx, filename, path, sizeof(path)) < 0) {
            dir_printf(out, "Permission denied: '%s'\n", arg);
            return true;
        }

        struct stat cat_st;
        if (stat(path, &cat_st) != 0) {
            dir_printf(out, "Cannot open '%s': %s\n", arg, strerror(errno));
            return true;
        }

        FILE* f = fopen(path, "r");
        if (!f) {
            dir_printf(out, "Cannot open '%s': %s\n", arg, strerror(errno));
            return true;
        }
        char buf[256];
        size_t text_len = 0;
        while (fgets(buf, sizeof(buf), f)) {
            out.append(buf);
            text_len += strlen(buf);
        }
        fclose(f);
        if (text_len == 0 && cat_st.st_size > 0) {
            dir_printf(out, "(binary, size: %ld)\n", (long)cat_st.st_size);
        } else {
            out.append("\n");
        }
        return true;
    }

    if (strncmp(line, "/rm", 3) == 0 && (line[3] == '\0' || line[3] == ' ')) {
        const char* arg = line + 3;
        while (*arg == ' ') arg++;

        if (*arg == '\0') {
            out.append("Usage: /rm FILE\n");
            return true;
        }

        /* Ensure path starts with / for resolve */
        char filename[PATH_MAX];
        if (arg[0] != '/') {
            snprintf(filename, sizeof(filename), "/%s", arg);
        } else {
            snprintf(filename, sizeof(filename), "%s", arg);
        }

        char path[PATH_MAX];
        if (mik__resolve_fs_root(repl_ctx, filename, path, sizeof(path)) < 0) {
            dir_printf(out, "Permission denied: '%s'\n", arg);
            return true;
        }

        if (remove(path) != 0) {
            dir_printf(out, "Cannot remove '%s': %s\n", arg, strerror(errno));
            return true;
        }

        dir_printf(out, "Removed '%s'\n", arg);
        return true;
    }

    if (strncmp(line, "/ls", 3) == 0 && (line[3] == '\0' || line[3] == ' ')) {
        const char* arg = line + 3;
        while (*arg == ' ') arg++;

        /* Default to root "/" if no arg */
        char dirname[PATH_MAX];
        if (arg[0] == '\0') {
            snprintf(dirname, sizeof(dirname), "/");
        } else if (arg[0] != '/') {
            snprintf(dirname, sizeof(dirname), "/%s", arg);
        } else {
            snprintf(dirname, sizeof(dirname), "%s", arg);
        }

        char path[PATH_MAX];
        if (mik__resolve_fs_root(repl_ctx, dirname, path, sizeof(path)) < 0) {
            dir_printf(out, "Permission denied: '%s'\n", arg[0] ? arg : "/");
            return true;
        }

        DIR* dir = opendir(path);
        if (!dir) {
            dir_printf(out, "Cannot open '%s': %s\n", arg[0] ? arg : "/", strerror(errno));
            return true;
        }
        const char* trailing = (dirname[strlen(dirname) - 1] == '/') ? "" : "/";
        struct dirent* entry;
        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            char child_path[PATH_MAX];
            snprintf(child_path, sizeof(child_path), "%s/%s", path, entry->d_name);
            DIR* child = opendir(child_path);
            if (child) {
                closedir(child);
                dir_printf(out, "  %s%s%s/\n", dirname, trailing, entry->d_name);
            } else {
                dir_printf(out, "  %s%s%s\n", dirname, trailing, entry->d_name);
            }
        }
        closedir(dir);
        return true;
    }

    if (strcmp(line, "/exit") == 0) {
        repl_active = false;
        return true;
    }

    dir_printf(out, "Unknown command: %s (try /help)\n", line);
    return true;
}

/* ── Public API ──────────────────────────────────────────────────── */

bool MIK_IsReplActive(void) {
    return repl_active;
}

bool mik__repl_is_evaluating(void) {
    return repl_evaluating;
}

bool mik__repl_is_paused(void) {
    return repl_paused;
}

void mik__repl_set_paused(bool paused) {
    if (paused != repl_paused) {
        if (paused) {
            mik__watchdog_pause_begin(repl_mik_rt);
        } else {
            mik__watchdog_pause_end(repl_mik_rt);
        }
    }
    repl_paused = paused;
}

/* ── Protocol completions helper ─────────────────────────────────── */

/* Build CBOR completion response from a partial expression.
 * Uses the same property-walking logic as completion_callback. */
static std::vector<uint8_t> proto_complete(JSContext* ctx, const char* partial, size_t len) {
    CompletionBuf cb{};
    const char* argv[1] = {partial};
    completion_callback(cb, 1, argv);

    /* Two-pass CBOR encode: {"prefix": tstr, "items": [tstr, ...]}. The
     * measuring pass needs a non-null base: zero-length appends still hit
     * memcpy, and memcpy(NULL, ..., 0) is undefined behavior. */
    static uint8_t measure_base;
    nanocbor_encoder_t enc;
    nanocbor_encoder_init(&enc, &measure_base, 0);
    nanocbor_fmt_map(&enc, 2);
    nanocbor_put_tstr(&enc, "prefix");
    nanocbor_put_tstrn(&enc, partial, len);
    nanocbor_put_tstr(&enc, "items");
    nanocbor_fmt_array(&enc, cb.count);
    for (int i = 0; i < cb.count; i++) {
        nanocbor_put_tstr(&enc, cb.bufs[i]);
    }
    size_t needed = nanocbor_encoded_len(&enc);

    std::vector<uint8_t> buf(needed);
    nanocbor_encoder_init(&enc, buf.data(), needed);
    nanocbor_fmt_map(&enc, 2);
    nanocbor_put_tstr(&enc, "prefix");
    nanocbor_put_tstrn(&enc, partial, len);
    nanocbor_put_tstr(&enc, "items");
    nanocbor_fmt_array(&enc, cb.count);
    for (int i = 0; i < cb.count; i++) {
        nanocbor_put_tstr(&enc, cb.bufs[i]);
    }
    return buf;
}

/* ── Protocol-mode REPL ──────────────────────────────────────────── */

/* Fills ready_buf/ready_len with CBOR device info:
 * {"chip": tstr, "id": tstr, "v": tstr, "board": tstr, "proto": uint
 * (MIK_PROTO_REV), "fw": tstr (when built with MIK_BOARD_NAME), "name": tstr
 * (only when named), "features": [tstr] (when built with MIK_FW_FEATURES; host
 * builds omit it), "natives": [tstr]}.
 * `board` is mik__board_name(). `features` lists the firmware features the
 * build compiled in (from the comma-separated MIK_FW_FEATURES define), so the
 * host knows which feature-gated builtins this firmware carries. `natives`
 * lists the registered C modules outside the core namespace (package native
 * modules compiled in, e.g. "@mikrojs/drivers/sh8601"; empty on a generic
 * build), so the host can refuse an app importing one this firmware lacks.
 * `fw` is the firmware identity: the name the build set (MIK_BOARD_NAME). `board`
 * reports the same unless `mikro flash` wrote a board's name into a generic
 * image (mik__board_name). The host only auto-flashes its bundled image over
 * a device whose identity matches that image's name; omitting it reads as
 * firmware predating identity reporting, which the host treats as its own
 * bundled firmware.
 * `name` carries the raw `[rev, name]` pair from mik.sys, so the host reads the
 * name and its revision together and can never see them out of step. Omitted
 * entirely when the device has never been named, which the host reads as
 * revision 0.
 *
 * Rebuilt per CMD_HELLO rather than cached at protocol open: the running app
 * can adopt a registry name mid-session, and a host holding a revision from the
 * opening handshake would write its next rename at a stale revision, which the
 * registry then reads as behind and reverts.
 *
 * Emitted in reply to a client CMD_HELLO, and once unprompted from
 * MIK_ProtocolOpen so a host that kept its link open across a reboot learns
 * the runtime is new (see there). */
static void refresh_ready(MIKReplTransport* transport);

/* A package's native module, under the public specifier apps import
 * ("@mikrojs/drivers/sh8601"). native: names are internal, and the host only
 * compares public specifiers, so they would only take buffer space. */
static bool is_package_module(const char* name) {
    return strncmp(name, "native:", 7) != 0 && strncmp(name, "mikro/", 6) != 0;
}

/* Encodes the MSG_READY map into buf, or measures it when buf is null. Returns
 * the length the encoding needs, which exceeds cap when it did not fit. */
static size_t encode_ready(uint8_t* buf, size_t cap, const char* chip, const char* id,
                           const char* version, const char* board, const char* fw,
                           const char* name, const char* features, bool natives, bool mem) {
    /* Measuring calls pass buf=NULL; substitute a non-null base so
     * zero-length appends never hand memcpy a null pointer (UB). */
    static uint8_t measure_base;
    nanocbor_encoder_t enc;
    nanocbor_encoder_init(&enc, buf ? buf : &measure_base, buf ? cap : 0);
    nanocbor_fmt_map(&enc, 5 + (fw ? 1 : 0) + (name ? 1 : 0) + (features ? 1 : 0) +
                               (natives ? 1 : 0) + (mem ? 3 : 0));
    nanocbor_put_tstr(&enc, "chip");
    nanocbor_put_tstr(&enc, chip);
    nanocbor_put_tstr(&enc, "id");
    nanocbor_put_tstr(&enc, id);
    nanocbor_put_tstr(&enc, "v");
    nanocbor_put_tstr(&enc, version);
    nanocbor_put_tstr(&enc, "board");
    nanocbor_put_tstr(&enc, board);
    nanocbor_put_tstr(&enc, "proto");
    nanocbor_fmt_uint(&enc, MIK_PROTO_REV);
    if (fw) {
        nanocbor_put_tstr(&enc, "fw");
        nanocbor_put_tstr(&enc, fw);
    }
    if (name) {
        nanocbor_put_tstr(&enc, "name");
        nanocbor_put_tstr(&enc, name);
    }
    if (features) {
        /* `features` is the comma-separated MIK_FW_FEATURES string. */
        size_t count = 0;
        if (*features) {
            count = 1;
            for (const char* p = features; *p; p++) {
                if (*p == ',') count++;
            }
        }
        nanocbor_put_tstr(&enc, "features");
        nanocbor_fmt_array(&enc, count);
        const char* p = features;
        while (*p) {
            const char* comma = strchr(p, ',');
            size_t len = comma ? (size_t)(comma - p) : strlen(p);
            nanocbor_put_tstrn(&enc, p, len);
            p = comma ? comma + 1 : p + len;
        }
    }
    if (natives) {
        size_t count = 0;
        for (mik_module_desc_t* d = mik__module_registry_head; d != nullptr; d = d->next) {
            if (is_package_module(d->name)) count++;
        }
        nanocbor_put_tstr(&enc, "natives");
        nanocbor_fmt_array(&enc, count);
        for (mik_module_desc_t* d = mik__module_registry_head; d != nullptr; d = d->next) {
            if (is_package_module(d->name)) nanocbor_put_tstr(&enc, d->name);
        }
    }
    if (mem) {
        nanocbor_put_tstr(&enc, "heapFree");
        nanocbor_fmt_uint(&enc, boot_heap_free);
        nanocbor_put_tstr(&enc, "sysFree");
        nanocbor_fmt_uint(&enc, boot_system_free);
        nanocbor_put_tstr(&enc, "memRes");
        nanocbor_fmt_uint(&enc, boot_mem_reserved);
    }
    return nanocbor_encoded_len(&enc);
}

static void refresh_ready(MIKReplTransport* transport) {
    const char* chip = transport->chip_name ? transport->chip_name : "unknown";
    const char* id = MIK_GetPlatform()->get_device_id();
    const char* version =
#ifdef MIK_FW_VERSION
        MIK_FW_VERSION;
#else
        "0.0.0-dev";
#endif
    const char* fw =
#ifdef MIK_BOARD_NAME
        MIK_BOARD_NAME;
#else
        nullptr;
#endif
    const char* name =
        MIK_GetPlatform()->get_device_name ? MIK_GetPlatform()->get_device_name() : nullptr;
    const char* board = mik__board_name();
    const char* features =
#ifdef MIK_FW_FEATURES
        MIK_FW_FEATURES;
#else
        nullptr;
#endif
    /* Measured against a null buffer first. nanocbor stops writing at the buffer
     * end but still reports the length it would have needed, so ready_len must
     * come from a run that actually fit: sending the measured length would read
     * past ready_buf. Fields go in order of how little losing them costs.
     * The memory figures first (below). Then `natives`: without it the host
     * skips the native module gate, as it does for firmware that predates it.
     * Then `features`: without it the host treats the firmware as legacy and
     * skips the feature gate, which is how every older firmware behaves. Then
     * `name`, dropped whole rather than truncated, since a partial pair decodes
     * as a different name at the host. `fw` last: a dropped `fw` reads as the
     * host's own bundled firmware, re-enabling the auto-reflash the identity
     * exists to prevent. `board` and the core fields are never dropped. */
    bool mem = boot_mem_captured;
    bool natives = true;
    /* Diagnostics are the first thing to go when the map does not fit: losing
     * them costs a memory figure, while losing `name` or `fw` breaks identity. */
    if (mem && encode_ready(nullptr, 0, chip, id, version, board, fw, name, features, natives,
                            mem) > sizeof(ready_buf)) {
        mem = false;
    }
    if (natives && encode_ready(nullptr, 0, chip, id, version, board, fw, name, features,
                                natives, mem) > sizeof(ready_buf)) {
        natives = false;
    }
    if (features && encode_ready(nullptr, 0, chip, id, version, board, fw, name, features,
                                 natives, mem) > sizeof(ready_buf)) {
        features = nullptr;
    }
    if (name && encode_ready(nullptr, 0, chip, id, version, board, fw, name, features, natives,
                             mem) > sizeof(ready_buf)) {
        name = nullptr;
    }
    if (fw && encode_ready(nullptr, 0, chip, id, version, board, fw, name, features, natives,
                           mem) > sizeof(ready_buf)) {
        fw = nullptr;
    }
    ready_len = encode_ready(ready_buf, sizeof(ready_buf), chip, id, version, board, fw, name,
                             features, natives, mem);
    if (ready_len > sizeof(ready_buf)) ready_len = 0;
}

void MIK_ProtocolOpen(MIKReplTransport* transport) {
    if (repl_active) return;

    repl_transport = transport;
    repl_protocol_mode = true;
    repl_paused = false;
    repl_active = true;
    s_stop_session = false;
    show_depth = 2;
    show_hidden = false;

    /* Announce the boot, unprompted. A host whose serial link survives the
     * reboot (USB-UART bridges keep the port open, unlike USB serial JTAG)
     * has no other way to learn the runtime is gone: MSG_READY otherwise
     * only answers CMD_HELLO, which nothing sends while a session is up, so
     * a client waiting for the result of an eval that restarted the device
     * (restart(), deep sleep, a panic) waits forever. Console output is
     * already TLV-framed from here on, so this costs one frame and changes
     * nothing for a passive viewer. Dropped silently when nothing is
     * draining the console. */
    refresh_ready(transport);
    mik__proto_send(transport, MIK_MSG_READY, ready_buf, ready_len);
}

void MIK_CaptureBootMemory(MIKRuntime* mik_rt) {
    if (!mik_rt || boot_mem_captured) return;
    JSMemoryUsage mem;
    JS_ComputeMemoryUsage(JS_GetRuntime(MIK_GetJSContext(mik_rt)), &mem);
    boot_heap_free = mem.malloc_limit > (int64_t)mem.malloc_size
                         ? (uint32_t)(mem.malloc_limit - (int64_t)mem.malloc_size)
                         : 0;
    boot_system_free = (uint32_t)MIK_GetPlatform()->get_free_system_mem();
    boot_mem_reserved = mik_rt->config.mem_reserved;
    boot_mem_captured = true;
}

void MIK_ProtocolAttach(MIKRuntime* mik_rt) {
    if (!mik_rt) return;
    repl_ctx = MIK_GetJSContext(mik_rt);
    repl_mik_rt = mik_rt;
    /* Fallback for boot paths that don't capture explicitly. First attach
     * only: in test mode a fresh runtime attaches per file, and those would
     * otherwise overwrite the boot floor with per-test figures. */
    MIK_CaptureBootMemory(mik_rt);
}

void MIK_ProtocolDetach(void) {
    repl_ctx = nullptr;
    repl_mik_rt = nullptr;
}

void MIK_ProtocolExit(void) { s_exit_serve_loop = true; }

void MIK_ProtocolStop(void) {
    s_stop_session = true;
    s_exit_serve_loop = true;
}

bool mik__proto_stop_requested(void) { return s_stop_session; }

bool MIK_ProtocolServeUntilHello(int timeout_ms) {
    s_exit_on_hello = true;
    s_hello_deadline_us = MIK_GetPlatform()->get_boot_us() + (int64_t)timeout_ms * 1000;
    MIK_ProtocolServeLoop();
    bool hello_seen = !s_exit_on_hello;
    s_exit_on_hello = false;
    s_hello_deadline_us = 0;
    return hello_seen;
}

void MIK_ProtocolClose(void) {
    if (repl_transport && repl_transport->session_end) {
        repl_transport->session_end(repl_transport->session_end_ctx);
    }
    repl_active = false;
    repl_protocol_mode = false;
    if (repl_paused) {
        mik__watchdog_pause_end(repl_mik_rt);
    }
    repl_paused = false;
    repl_transport = nullptr;
    repl_ctx = nullptr;
    repl_mik_rt = nullptr;
    s_exit_serve_loop = false;
    s_stop_session = false;
    /* A port that restarts the app in place opens a session per app run, and
     * the next one may boot with another memReserved. */
    boot_mem_captured = false;
    MIK_GetPlatform()->log(MIK_LOG_INFO, TAG, "Protocol REPL exited");
}

void MIK_ProtocolServeLoop(void) {
    if (!repl_active || !repl_transport) return;

    MIKReplTransport* transport = repl_transport;
    const MIKPlatform* platform = MIK_GetPlatform();
    s_exit_serve_loop = s_stop_session;

    while (repl_active && !s_exit_serve_loop) {
        uint8_t cmd_type;
        uint32_t payload_len;

        /* Read the next command header. mik__proto_read_exact pumps the
         * runtime event loop while waiting, and bails on MIK_ProtocolExit
         * so a supervisor ending the per-test serve loop (via
         * __testFileDone) returns promptly instead of waiting for a CLI
         * command the CLI isn't going to send. */
        if (!proto_read_header(transport, &cmd_type, &payload_len)) {
            break;
        }

        JSContext* ctx = repl_ctx;

        /* REPL commands: read full payload (small), handle internally */
        if (cmd_type >= MIK_CMD_EVAL && cmd_type <= MIK_CMD_HELLO) {
            std::string payload;
            if (!proto_read_payload(transport, payload_len, payload)) {
                break;
            }

            switch (cmd_type) {
            case MIK_CMD_EVAL: {
                /* Rewrite const/let -> var, wrap object literals */
                std::string code = repl_rewrite_const_let(payload.c_str());
                code = repl_maybe_wrap_object(code);

                int64_t t0 = platform->get_boot_us();

                repl_evaluating = true;
                repl_async_skipped = false;
                mik__blocking_begin(repl_mik_rt);
                JSValue result = repl_eval_and_pump(ctx, code.c_str(), code.size());
                repl_evaluating = false;

                if (repl_async_skipped) {
                    static const char info[] = "Promise detached (app is paused)";
                    mik__proto_send(transport, MIK_MSG_INFO, info, sizeof(info) - 1);
                    repl_async_skipped = false;
                }

                if (JS_IsException(result)) {
                    JSValue exc = JS_GetException(ctx);

                    /* A synchronous throw never reaches mik_dump_error, so
                     * consume the blocking-timeout flag here. */
                    mik__watchdog_report_blocking(repl_mik_rt);

                    /* Format the error */
                    std::string msg = "Uncaught ";
                    if (JS_IsObject(exc)) {
                        {
                            MIKValue name_val(ctx, JS_GetPropertyStr(ctx, exc, "name"));
                            MIKValue msg_val(ctx, JS_GetPropertyStr(ctx, exc, "message"));
                            if (JS_IsException(name_val.get()) || JS_IsException(msg_val.get())) {
                                JS_FreeValue(ctx, JS_GetException(ctx));
                            }
                            const char* name = JS_IsString(name_val.get())
                                                   ? JS_ToCString(ctx, name_val.get())
                                                   : nullptr;
                            const char* emsg = JS_IsString(msg_val.get())
                                                   ? JS_ToCString(ctx, msg_val.get())
                                                   : nullptr;

                            if (name && name[0]) {
                                msg += name;
                                if (emsg && emsg[0]) {
                                    msg += ": ";
                                    msg += emsg;
                                }
                            } else if (emsg && emsg[0]) {
                                msg += emsg;
                            } else {
                                msg += mik_inspect(ctx, exc);
                            }

                            if (name) JS_FreeCString(ctx, name);
                            if (emsg) JS_FreeCString(ctx, emsg);
                        }

                        MIKValue stack_val(ctx, JS_GetPropertyStr(ctx, exc, "stack"));
                        if (JS_IsException(stack_val.get())) {
                            JS_FreeValue(ctx, JS_GetException(ctx));
                        }
                        if (JS_IsString(stack_val.get())) {
                            const char* stack = JS_ToCString(ctx, stack_val.get());
                            if (stack && stack[0]) {
                                msg += "\n";
                                msg += stack;
                            }
                            if (stack) JS_FreeCString(ctx, stack);
                        }
                    } else {
                        msg += mik_inspect(ctx, exc);
                    }

                    JS_FreeValue(ctx, exc);

                    /* Timing precedes the error so the CLI can render it on that line. */
                    repl_send_timing(transport, t0);
                    mik__proto_send(transport, MIK_MSG_EVAL_ERROR, msg.c_str(), msg.size());
                } else if (!JS_IsUndefined(result)) {
                    std::string inspected = mik_inspect(ctx, result, show_depth, false, show_hidden);

                    /* Set globalThis._ = result */
                    MIKValue global(ctx, JS_GetGlobalObject(ctx));
                    JS_SetPropertyStr(ctx, global.get(), "_", JS_DupValue(ctx, result));

                    /* Timing precedes the result so the CLI can render it on that line. */
                    repl_send_timing(transport, t0);
                    mik__proto_send(transport, MIK_MSG_RESULT, inspected.c_str(),
                                    inspected.size());
                } else {
                    /* undefined result — send timing then an empty result so the CLI
                     * knows the eval finished. */
                    repl_send_timing(transport, t0);
                    mik__proto_send(transport, MIK_MSG_RESULT, nullptr, 0);
                }

                JS_FreeValue(ctx, result);

                /* Run GC and report reclaimed bytes */
                JSMemoryUsage gc_before;
                JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &gc_before);
                JS_RunGC(JS_GetRuntime(ctx));
                JSMemoryUsage gc_after;
                JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &gc_after);
                long gc_freed = (long)gc_before.malloc_size - (long)gc_after.malloc_size;
                if (gc_freed > 0) {
                    size_t free_mem = platform->get_free_system_mem();
                    char gc_info[128];
                    int gc_len = snprintf(gc_info, sizeof(gc_info),
                                          "GC reclaimed %ld bytes (%lu bytes free)", gc_freed,
                                          (unsigned long)free_mem);
                    mik__proto_send(transport, MIK_MSG_INFO, gc_info, gc_len);
                }
                break;
            }

            case MIK_CMD_COMPLETE: {
                auto cbor = proto_complete(ctx, payload.c_str(), payload.size());
                mik__proto_send(transport, MIK_MSG_COMPLETIONS, cbor.data(), cbor.size());
                break;
            }

            case MIK_CMD_DIRECTIVE: {
                std::string out;
                handle_directive_impl(ctx, payload.c_str(), out);
                mik__proto_send(transport, MIK_MSG_INFO, out.c_str(), out.size());
                break;
            }

            case MIK_CMD_EXIT:
                repl_active = false;
                break;

            case MIK_CMD_HELLO:
                /* Client-initiated handshake: rebuild so the name pair is
                 * current, then reply. */
                refresh_ready(transport);
                mik__proto_send(transport, MIK_MSG_READY, ready_buf, ready_len);
                if (s_exit_on_hello) {
                    s_exit_on_hello = false;
                    s_exit_serve_loop = true;
                }
                break;
            }
        } else {
            /* Non-REPL command: forward to platform handler with unread payload.
             * The handler reads payload bytes directly from the transport. */
            if (transport->command_handler) {
                transport->command_handler(transport, cmd_type, payload_len,
                                          transport->command_handler_ctx);
            } else {
                /* No handler: drain the payload to stay in sync */
                mik__proto_drain(transport, payload_len);
            }
        }

        /* Pump event loop between commands. Skip both timers/callbacks AND
         * microtasks when paused — draining microtasks runs user .then
         * handlers, which can interleave MSG_LOG output with deploy traffic
         * or race the staged-file swap. */
        if (repl_mik_rt && !repl_paused) {
            MIK_Loop(repl_mik_rt);
        }
    }
}

