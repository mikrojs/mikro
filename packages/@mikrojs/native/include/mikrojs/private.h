#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mikrojs/cutils_wrap.h"
#include "mikrojs/mikrojs.h"
#include "quickjs.h"

#define MIK_TIMER_MAX_ARGS 4
#define MIK_MAX_DUE_TIMERS 16
#define MIK_STDIN_BUF_SIZE 256

#ifndef PATH_MAX
#define PATH_MAX 255
#endif

typedef struct MIKTimerEntry {
    uint32_t id;
    // is it an interval or a one-shot timer?
    bool is_interval;
    // original timeout (delay) value in microseconds
    int64_t timeout;
    // next deadline in microseconds
    int64_t next_deadline;
    JSValue func;
    int argc;
    JSValue argv[MIK_TIMER_MAX_ARGS];
} MIKTimerEntry;

typedef struct MIKTimers {
    std::vector<MIKTimerEntry> entries;
    // note: start at 1 to avoid if (timerId) {...} bugs
    uint32_t next_timer_id = 1;
} MIKTimerRegistry;

/* Registered loop consumer */
struct MIKLoopConsumerEntry {
    MIKLoopConsumeFn consume_fn;
    MIKLoopDestroyFn destroy_fn;
};

/* A promise that rejected without a handler, awaiting the end-of-turn
 * unhandled-rejection check. Mirrors quickjs-libc's JSRejectedPromiseEntry:
 * we hold a reference to both the promise (matched by identity on `handle`)
 * and its reason (reported at flush time). */
struct MIKRejectedPromise {
    JSValue promise;
    JSValue reason;
};

/* Observable dispatch queue (defined in mik_observable.cpp). */
struct MIKObservableDispatch;

/* Result property names, atomized once so building a Result skips hashing
 * the C string. JS_ATOM_NULL until mik__result_init has run. */
struct MIKResultAtoms {
    JSAtom ok;
    JSAtom value;
    JSAtom error;
    JSAtom err;
    JSAtom code;
    JSAtom message;
    JSAtom name;
};

/* Lookups mik_inspect would otherwise repeat for every value; filled by
 * mik__inspect_register. */
struct MIKInspectCache {
    JSAtom inspect_symbol;     /* Symbol.for('mikrojs.inspect') */
    JSAtom to_string_tag;      /* Symbol.toStringTag */
    JSValue object_proto;      /* Object.prototype */
    JSClassID object_class_id; /* class of plain objects */
};

struct MIKRuntime {
    MIKRunOptions options;
    MIKConfig config;
    JSRuntime* rt;
    JSContext* ctx;
    bool freeing;
    bool stop_requested;  /* Set by promise rejection tracker to stop the loop */
    /* Set by MIK_EnableTestHelpers — the test supervisor wants stop_requested
     * to bubble up cleanly so it can synthesize a failing-test event and move
     * to the next file. Without this flag, MIK_Stop would arm a panic-restart
     * deadline and reboot the whole device mid-manifest on the first async
     * rejection. */
    bool test_mode;
    /* Deferred restart deadline (boot_us, 0 = no pending restart). Set by
     * MIK_Stop when an uncaught exception happens with a protocol REPL
     * attached: the serve loop keeps reading commands until the deadline so
     * the host can still deploy/clean/--recover during the grace window,
     * then platform->restart() fires from MIK_Loop. */
    int64_t restart_at_us;
    /* Watchdog state (mik_watchdog.cpp). All per-runtime, no atomics needed.
     * blocking_start_us == 0 means "stamp on the next interrupt poll"; the
     * handler switches itself off when it fires and back on at mik__blocking_begin. */
    int64_t blocking_start_us;
    bool blocking_armed;
    /* Set when the limit is hit, consumed by the error dump that reports it. */
    bool blocking_tripped;
    /* Feed deadline: last feed()/re-stamp; feed_armed clears when it fires. */
    int64_t feed_last_us;
    bool feed_armed;
    /* Awake budget: deploy-pause time credited against get_boot_us(). */
    int64_t awake_pause_offset_us;
    bool awake_armed;
    /* Boot-clock stamp of the current pause; 0 = not paused. */
    int64_t pause_start_us;
    const char* fs_base_path;
    const char* app_dir; /* Module root under fs_base_path; see MIK_SetAppDir */
    const char* fs_root;  /* Sandbox root for mikrojs/fs operations (separate from module resolution) */
    size_t fs_limit;      /* Max bytes for fs_root (0 = unlimited) */
    /* Cached bytes used under fs_root. Populated lazily on the first quota
     * check; adjusted in-place on write/unlink so the O(tree) walk only
     * happens once per run, not per write. Callers invalidate by setting
     * fs_used_known=false when they can't cheaply compute the delta. */
    size_t fs_used;
    bool fs_used_known;
    /* Max bytes a single readFile() call will return. Files larger than
     * this throw FSError(EFBIG); callers use open() for streaming. */
    size_t fs_read_max;
    MIKTimerRegistry* timers;
    std::vector<MIKLoopConsumerEntry> loop_consumers;
    /* Handles kept alive by MIK_KeepHandle; each entry owns a reference. */
    std::vector<JSValue> kept_handles;
    /* Promises that rejected without a handler, awaiting the end-of-turn
     * unhandled-rejection check. The host rejection tracker adds a promise
     * here on `reject` and removes it on `handle`; whatever remains after a
     * microtask drain (mik__execute_jobs) is a genuine unhandled rejection
     * and gets reported. This deferral mirrors the HTML/WinterCG algorithm
     * and is what prevents a transiently-unhandled promise (e.g. an async
     * function's result promise, rejected synchronously before `await`
     * attaches its handler) from being reported. Entries hold dup'd
     * references owned by this vector and freed when removed or flushed. */
    std::vector<MIKRejectedPromise> pending_rejections;
    /* Shared prototype for Result objects ({ok, value} / {ok, error}) created
     * by mik__result_ok/mik__result_err and the native:mikro/result ok()/err()
     * functions.  Holds .map/.mapErr/.andThen/.match/.orDefault/.orPanic +
     * Symbol.for('mikrojs.inspect').  Initialized eagerly by mik__result_init
     * and freed in MIK_FreeRuntime. */
    JSValue result_proto;
    /* Frozen {ok: true} singleton returned (via JS_DupValue) from
     * mik__result_ok_void. Safe to share because Result is immutable by
     * convention, and the singleton is frozen + non-extensible. */
    JSValue result_ok_void_singleton;
    /* Freed in MIK_FreeRuntime after JS_FreeContext, once nothing can build a Result. */
    MIKResultAtoms result_atoms;
    /* Values freed before JS_FreeContext, atoms after it. */
    MIKInspectCache inspect_cache;
    /* Shared BodyConsumedError constructor for the native mikro/http/helpers
     * module. Created lazily on first http module init, freed in
     * MIK_FreeRuntime. */
    JSValue http_body_consumed_ctor;
    /* Private-symbol atom marking error objects mik__report_uncaught already
     * reported. Created with the runtime, freed after JS_FreeContext. */
    JSAtom reported_atom;
    JSValue env_obj;  /* Frozen object with env vars, set on import.meta.env */
    /* Thrown by mik__panic_oom. Built at startup: with the heap full, QuickJS
     * throws null instead of an Error. */
    JSValue oom_error;
    struct {
        JSValue on_data;  /* JS callback for stdin data, JS_UNDEFINED when not listening */
    } stdin_state;
    /* Env vars stored before runtime init (for building env_obj) */
    std::vector<std::pair<std::string, std::string>> env_vars;
    /* Opaque per-module data slots for platform-specific modules.
     * Used by registered native modules to store their state on the runtime.
     * Indexed by MIK_ReserveModuleSlot(), which is process-wide, so a slot
     * means the same module in every runtime. */
    void* module_data[MIK_MODULE_DATA_SLOTS] = {};
    /* Virtual modules: name → JS source.  Checked by the module loader before
     * the builtin bytecode table, allowing host-side JS to override any
     * native:* C module (e.g. mocking device modules for desktop dev). */
    std::unordered_map<std::string, std::string> virtual_modules;
    /* Module dependency graph, populated by mik_module_normalizer on every
     * successful normalization call. module_imports[A] = set of modules A
     * statically imports; module_importers[B] = set of modules that import B.
     * Both are keyed by normalized module names (the same strings that
     * appear as JSAtom values on JSModuleDef). Used by mik__unload_module to
     * locate orphaned transitive dependencies. Edges for non-module bases
     * (REPL input, "<input>", task wrappers) are skipped. */
    std::unordered_map<std::string, std::unordered_set<std::string>> module_imports;
    std::unordered_map<std::string, std::unordered_set<std::string>> module_importers;
    /* Optional preprocessor called on module source before compilation.
     * Returns a malloc'd string (caller frees), or NULL to use original source.
     * To fail the load, throw on the runtime's context and return NULL.
     * Used by the Node.js addon to strip TypeScript types. */
    char* (*preprocess_fn)(const char* filename, const char* source, size_t source_len,
                           size_t* out_len, void* opaque) = nullptr;
    void* preprocess_opaque = nullptr;
    /* Optional error handler called with the exception value before mik_dump_error
     * consumes it.  The handler receives the exception as a borrowed JSValue
     * (do NOT free it).  Used by the Node.js addon to forward errors to the host. */
    void (*error_handler_fn)(JSContext* ctx, JSValue error, void* opaque) = nullptr;
    void* error_handler_opaque = nullptr;
    /* Memory profiling: per-module load deltas. Vector capacity is reserved
     * up-front when profiling is enabled so loads don't trigger reallocations
     * that would themselves be visible to JS_ComputeMemoryUsage. The vector
     * itself lives in the regular C++ heap, not the js_malloc pool, so it's
     * invisible to the numbers we're measuring. */
    bool profile_enabled = false;
    std::vector<MIKProfileEntry> profile_entries;
    size_t profile_baseline = 0; /* malloc_size at profiling start */
    /* OOM signalling: flag set by MIK_ReportOOM() when the detection code
     * thinks the runtime is at or past its QuickJS memory ceiling. Cleared
     * by MIK_ConsumeOOMFlag(). Cold path — not read during bytecode
     * execution or allocation, so it adds zero runtime tax. */
    bool oom_flagged = false;
    MIKOOMHandlerFn oom_handler_fn = nullptr;
    void* oom_handler_opaque = nullptr;
    /* Optional handler for __testEmit when not running in protocol mode.
     * The firmware uses protocol mode + mik__repl_proto_send_output to
     * deliver MSG_TEST frames; the Node addon registers a handler here
     * that pushes the same payload onto the host bridge so vitest-style
     * test runners (mikro sim test) can receive events without going
     * through the wire protocol. NULL means __testEmit is a no-op. */
    void (*test_emit_fn)(const char* json, size_t len, void* opaque) = nullptr;
    void* test_emit_opaque = nullptr;
    /* Observable dispatch trampoline state (FIFO + active flag). Allocated by
     * mik__observable_init, freed via mik__observable_dispatch_free. Empty
     * outside an active dispatch, so teardown never sees live JSValues. */
    struct MIKObservableDispatch* observable_dispatch = nullptr;
};

void mik__pub_fs_register(JSContext* ctx);
void mik__stdio_init(JSContext* ctx, JSValue ns);
void mik__sys_api_init(JSContext* ctx, JSValue ns);
/* Name of this build: MIK_BOARD_NAME if defined, else "<chip>-generic" on
 * device, "generic" on host. Static storage, never NULL. */
const char* mik__firmware_name(void);
/* The board: the name `mikro flash` wrote into the image when it flashed the
 * generic firmware for a board, else mik__firmware_name(). Static storage,
 * never NULL. */
const char* mik__board_name(void);
void mik__text_encoding_init(JSContext* ctx, JSValue global);
/* UTF-8 pass shared by TextDecoder and the http body drain: each maximal
 * invalid subpart becomes one U+FFFD, as in WHATWG decoding. A null `out` only
 * counts; returns the output length. With `hold_tail`, an incomplete final
 * sequence is left out and its byte count stored in *tail. *replaced reports
 * whether anything was replaced: the length alone can't tell, since a 3-byte
 * invalid prefix and its U+FFFD are the same size. */
size_t mik__utf8_replace(const uint8_t* in, size_t len, bool hold_tail, uint8_t* out,
                         size_t* tail, bool* replaced);
/* QuickJS encodes a lone surrogate as a 3-byte ED A0..BF sequence, which is
 * not UTF-8. The first reports whether `p` has one; the second replaces each
 * with U+FFFD (also 3 bytes) in place. */
bool mik__utf8_has_lone_surrogate(const uint8_t* p, size_t len);
void mik__utf8_replace_lone_surrogates(uint8_t* p, size_t len);
void mik__abort_init(JSContext* ctx, JSValue global_obj);

[[nodiscard]] JSValue mik_new_error(JSContext* ctx, int err);
JSValue mik_throw_errno(JSContext* ctx, int err);

void mik__execute_jobs(JSContext* ctx);
/* End-of-turn unhandled-rejection check; called after each microtask drain. */
void mik__flush_unhandled_rejections(JSContext* ctx);
/* Microseconds until MIK_Loop next has work: 0 now, -1 none. Counts timers, the
 * restart, feed and awake deadlines and the UDP poll. Code that queues work for a
 * loop consumer calls MIK_Wake; a consumer's own deadlines wait for the caller's cap. */
int64_t mik__next_wake_us(MIKRuntime* mik_rt);
JSModuleDef* mik__load_builtin(JSContext* ctx, const char* name);
/* Whether the bytecode builtin table holds `name`; `needs` gets the native
 * module it imports, or NULL. */
bool mik__find_builtin(const char* name, const char** needs);
/* Whether app code can import `name` from the firmware (a mikro/ builtin, a package's
 * native module), checked without loading it. False for native:* and paths. */
bool mik__module_available(JSContext* ctx, const char* name);
/* Leaves the error for a builtin that mik__load_builtin returned NULL for. */
void mik__throw_builtin_load_error(JSContext* ctx, const char* name);
[[nodiscard]] int mik__load_file(JSContext* ctx, DynBuf* dbuf, const char* filename);
void mik__resolve_fs_path(JSContext* ctx, const char* module_name, char* out, size_t out_size);
[[nodiscard]] int mik__resolve_fs_root(JSContext* ctx, const char* path, char* out,
                                       size_t out_size);
size_t mik__fs_dir_usage(const char* dir_path);
JSModuleDef* mik_module_loader(JSContext* ctx, const char* module_name, void* opaque);
char* mik_module_normalizer(JSContext* ctx, const char* base_name, const char* name, void* opaque);

/* Unload a module by its normalized name. Walks the mikrojs-side import
 * dependency graph, recursively unloading any transitive dependency
 * whose importer set becomes empty (builtin prefixes native:, mikrojs/,
 * @mikrojs/ are anchored and skipped). Safe to call only on
 * modules in JS_MODULE_STATUS_EVALUATED state; returns the number of
 * modules actually freed, 0 if another live module statically imports it,
 * or -1 with a JS exception on invalid, mid-evaluation, or unknown modules. */
[[nodiscard]] int mik__unload_module(JSContext* ctx, const char* normalized_name);

/* Unload the module whose namespace object is `ns` (reverse lookup via
 * JS_FindModuleByNamespace, then mik__unload_module by name). Returns the
 * number of modules freed, 0 if `ns` is not a currently-loaded module's
 * namespace, or -1 with a pending JS exception. Backs `disposable()`. */
[[nodiscard]] int mik__unload_namespace(JSContext* ctx, JSValueConst ns);

/* True if `ns` is the namespace of a currently-loaded, non-anchored module
 * (i.e. one that disposable() is allowed to unload). */
bool mik__is_unloadable_namespace(JSContext* ctx, JSValueConst ns);

[[nodiscard]] int js_module_set_import_meta(JSContext* ctx, JSValue func_val, bool use_realpath,
                                            bool is_main);

MIKTimerRegistry* MIK_NewTimerRegistry(void);
MIKRuntime* MIK_NewRuntimeInternal(MIKRunOptions* options);
[[nodiscard]] JSValue MIK_EvalScript(JSContext* ctx, const char* filename);
[[nodiscard]] JSValue MIK_EvalModule(JSContext* ctx, const char* filename, bool is_main);
[[nodiscard]] JSValue MIK_EvalModuleContent(JSContext* ctx, const char* filename,
                                            const char* content, size_t len);

void mik__timers_init(JSContext* ctx, JSValue ns);
void mik__timers_consume(JSContext* ctx);
void mik__timers_destroy(JSContext* ctx);

void mik__stdin_consume(JSContext* ctx);

/* Console global (mik_console.cpp) */
void mik__console_init(JSContext* ctx, JSValue global_obj);
/* Reports an uncaught error/rejection. Dedups by error-object identity:
 * returns true if it reported, false if this same object was already
 * reported. */
bool mik__report_uncaught(JSContext* ctx, JSValue exc, bool in_promise = false);

/* Inspect (mik_inspect.cpp) */
std::string mik_inspect(JSContext* ctx, JSValue value, int depth = 2, bool colors = false,
                        bool show_hidden = false);
void mik__inspect_register(JSContext* ctx);

/* HTTP client modules mikro/http/helpers + mikro/http/request
 * (mik_http_client.cpp). Loaded lazily via the C-module table in
 * modules.cpp, not registered at runtime creation. */
JSModuleDef* mik__http_helpers_load(JSContext* ctx);
JSModuleDef* mik__http_request_load(JSContext* ctx);

/* Wifi client module mikro/wifi (mik_wifi_client.cpp), same lazy table. */
JSModuleDef* mik__wifi_client_load(JSContext* ctx);

/* Load `specifier` through the module loader on behalf of `importer` and
 * return its namespace (modules.cpp). Honors virtual-module overrides. */
[[nodiscard]] JSValue mik__load_module_ns(JSContext* ctx, const char* importer,
                                          const char* specifier, bool require_evaluated);

/* Timer registry (timers.cpp) — direct scheduling for native callbacks that
 * must not go through the JS setTimeout global. Schedule dups `func`. */
uint32_t MIK_Timer_Schedule(MIKTimers* timers, JSContext* ctx, JSValue func, int argc,
                            const JSValue* argv, int64_t timeout, bool is_interval, int64_t now);
bool MIK_Timer_UnSchedule(MIKTimers* timers, JSContext* ctx, uint32_t id);

/* CBOR module (mik_cbor.cpp) */
JSModuleDef* mik__cbor_init(JSContext* ctx);
/* mikro/cbor: the same two functions under the public name, served from the
 * C-module table in modules.cpp. */
JSModuleDef* mik__cbor_load(JSContext* ctx);

/* mikro/env (mikrojs.cpp): get/has/require over the runtime's env object. */
JSModuleDef* mik__env_load(JSContext* ctx);

/* Schema module (mik_schema.cpp). Registered lazily: the loader calls its
 * init on first import of native:mikro/schema. */
void mik__schema_register(void);

/* Result module (mik_result.cpp) */
JSModuleDef* mik__result_init(JSContext* ctx);

/* UDP module (mik_udp.cpp) */
JSModuleDef* mik__udp_init(JSContext* ctx);
/* True while a bound socket is open on ctx. Its datagrams are polled with
 * recvfrom once per loop pass, so mik__next_wake_us caps the wait meanwhile. */
bool mik__udp_has_open_sockets(JSContext* ctx);

/* Observable module (mik_observable.cpp) */
JSModuleDef* mik__observable_init(JSContext* ctx);
void mik__observable_dispatch_free(struct MIKRuntime* mik_rt);
/* mikro/observable/operators, loaded lazily through the C-module table. */
JSModuleDef* mik__observable_operators_load(JSContext* ctx);
/* Builds the same {observable, next, complete} triple as Observable.withEmitters(),
 * for C modules that expose event streams. Returns -1 with an exception pending;
 * on success the caller owns all three values. */
[[nodiscard]] int mik__observable_multicast_new(JSContext* ctx, JSValue* observable, JSValue* next,
                                                JSValue* complete);

/* Test runner module (mik_test.cpp): mikro/test, C-module table in modules.cpp. */
JSModuleDef* mik__test_load(JSContext* ctx);

/* A bare JS runtime that takes entropy and the monotonic clock from the
 * platform. NULL `mf` is the default allocator. Use it over JS_NewRuntime() on
 * a device: QuickJS finds no entropy source there and returns NULL. */
JSRuntime* mik__new_js_runtime(const JSMallocFunctions* mf);

/* Watchdog (mik_watchdog.cpp). */
/* Start a fresh blocking budget: top of each MIK_Loop pass, eval entry
 * points, REPL eval, and on return from a deliberately blocking native
 * (lightSleep). One store; the interrupt handler stamps on its next poll. */
void mik__blocking_begin(struct MIKRuntime* mik_rt);
/* JS_SetInterruptHandler callback; opaque is the MIKRuntime*. */
int mik__watchdog_interrupt(JSContext* ctx, void* opaque);
/* If the blocking deadline was hit, log the watchdog line and clear the
 * flag. Returns whether it did; callers print the error trace after. */
bool mik__watchdog_report_blocking(struct MIKRuntime* mik_rt);
/* Switch feed/awake on from mik_rt->config. Called once the config is set. */
void mik__watchdog_arm(struct MIKRuntime* mik_rt);
/* Feed and awake checks. Runs at the top of MIK_Loop after the restart_at_us
 * branch; a feed miss throws an uncatchable error into mik_rt->ctx, on an
 * awake overrun calls MIK_Stop directly. */
void mik__watchdog_check(struct MIKRuntime* mik_rt);
/* On return from lightSleep: fresh blocking budget and feed window. */
void mik__watchdog_wake(struct MIKRuntime* mik_rt);
/* Deploy/REPL pause bookkeeping: re-stamp the feed clock and credit the
 * paused span to the awake budget. */
void mik__watchdog_pause_begin(struct MIKRuntime* mik_rt);
void mik__watchdog_pause_end(struct MIKRuntime* mik_rt);
/* mikro/watchdog (`watchdog.feed()`), loaded through the lazy C-module table. */
JSModuleDef* mik__watchdog_load(JSContext* ctx);

bool mik__repl_is_evaluating(void);

/* REPL protocol mode (mik_repl.cpp) — used by mik_console.cpp, mik_stdio.cpp */
bool mik__repl_is_protocol_mode(void);
void mik__repl_proto_send_output(uint8_t msg_type, const void* data, size_t len);

/* Suspend/resume MIK_Loop pumping (timers + loop consumers). Microtasks
 * still drain so in-flight promises can settle. Used by mik_deploy.cpp to
 * freeze user code while a deploy is streaming in. */
bool mik__repl_is_paused(void);
void mik__repl_set_paused(bool paused);

/* ── Unified MIK Protocol ───────────────────────────────────────── */
/* Frame format: [type: u8][length: u32le][payload: bytes]          */

/* Escape hatch: raw byte that triggers hard restart */
#define MIK_CTRL_R 0x12

/* Header size: 1 (type) + 4 (u32le length) */
#define MIK_PROTO_HEADER_SIZE 5

/* Revision of this command set, sent in MSG_READY as "proto" so the host
 * knows which commands the device answers. Absent means 0.
 * 1: MIK_CMD_DEPLOY_CHECKSUM_LIST and MIK_CMD_DEPLOY_KEEP_MANY.
 * 2: MIK_CMD_DEPLOY_ERASE_ALL, and the app in /build: deploy names are relative to it.
 * 3: MIK_CMD_MATTER_DECOMMISSION, and Matter reads the mik.sys "matter_code" key.
 * 4: MSG_READY's features name ip and neopixel; the host assumes both below 4.
 * 5: MIK_CMD_CONFIG_COMPARE.
 * The CLI refuses to deploy to an older device. */
#define MIK_PROTO_REV 5

/* Device → CLI message types */
#define MIK_MSG_READY 0x01
#define MIK_MSG_LOG 0x02
#define MIK_MSG_WARN 0x03
#define MIK_MSG_ERROR 0x04
#define MIK_MSG_RESULT 0x05
#define MIK_MSG_INFO 0x06
#define MIK_MSG_COMPLETIONS 0x07
#define MIK_MSG_EVAL_ERROR 0x08
#define MIK_MSG_PROMPT 0x09
#define MIK_MSG_TEST 0x0B
#define MIK_MSG_DEBUG 0x0C
/* Emitted once after the last test file's run_done when the device drove
 * a supervisor-mode manifest. Signals "no more tests coming" to the CLI. */
#define MIK_MSG_MANIFEST_DONE 0x0D

#define MIK_MSG_OK 0x80
#define MIK_MSG_ERR 0x81
#define MIK_MSG_CHECKSUM_RESULT 0x82
#define MIK_MSG_CONFIG_ENTRIES 0x83
/* Chunk of file bytes streamed in response to MIK_CMD_FS_GET.
 * Multiple frames precede a final MSG_OK signaling end-of-file. */
#define MIK_MSG_FS_CHUNK 0x84

/* CLI → Device command types */
#define MIK_CMD_EVAL 0x10
#define MIK_CMD_COMPLETE 0x11
/* 0x12 reserved for CTRL_R hard-restart escape hatch */
#define MIK_CMD_DIRECTIVE 0x13
#define MIK_CMD_EXIT 0x14
#define MIK_CMD_HELLO 0x15

/* PUT opens the staged file and records the total size; the body arrives in
 * one or more PUT_CHUNK frames so a single TLV frame never exceeds the USJ
 * RX ring. PUT payload: u16le name_len | name | u32le total_size. */
#define MIK_CMD_DEPLOY_PUT 0x20
#define MIK_CMD_DEPLOY_DONE 0x21
#define MIK_CMD_DEPLOY_ABORT 0x22
#define MIK_CMD_DEPLOY_ERASE 0x23
/* PUT_CHUNK payload: file bytes (1..N). Appended to the file opened by the
 * preceding PUT; closed automatically when total_remaining reaches zero. */
#define MIK_CMD_DEPLOY_PUT_CHUNK 0x24
/* 0x25 formerly MIK_CMD_DEPLOY_ENV_CLEAR — no longer needed; deploy diffs env via CONFIG_DELETE */
#define MIK_CMD_DEPLOY_KEEP 0x26
#define MIK_CMD_DEPLOY_CHECKSUM 0x27
#define MIK_CMD_RESTART 0x28
#define MIK_CMD_RUNTIME_PAUSE 0x29
#define MIK_CMD_RUNTIME_RESUME 0x2A
/* Pull a file off the device. Payload: u16le path_len | path.
 * Device replies with zero-or-more MIK_MSG_FS_CHUNK frames followed by
 * MIK_MSG_OK on EOF, or MIK_MSG_ERR if the path can't be opened. */
#define MIK_CMD_FS_GET 0x2B
/* Clear the on-device log files (log.txt + log.txt.1). No payload.
 * Device suspends the logger, deletes both files, reopens a fresh
 * log.txt, and replies MIK_MSG_OK. No-op (still OK) when file logging
 * is disabled. */
#define MIK_CMD_LOG_RESET 0x2C
/* Stage a streamed .tgz build for install at the next boot. The build must
 * already be staged via DEPLOY_PUT("/.mikro/upload.tgz", size) + PUT_CHUNK frames;
 * the device verifies its SHA-256 now and the boot reconcile installs it on
 * a clean heap (adopt mode: comes up GOOD, no trial, no rollback baseline).
 * Payload: u16le checksum_len | checksum bytes. */
#define MIK_CMD_DEPLOY_BUILD 0x2D
/* Report and clear the outcome of the last adopt-mode boot install. No
 * payload. Reply is MIK_MSG_OK with:
 *   u8 status (0 none | 1 ok | 2 fail) | u16le chk_len | chk
 *   | u16le reason_len | reason | u16le detail_len | detail. */
#define MIK_CMD_DEPLOY_RESULT 0x2E
/* Every checksum the device holds, in one reply. No payload. Reply is
 * MIK_MSG_OK with: u16le file_count | one "<sha256 hex>  <name>\n" line per
 * manifest entry whose file is on disk. file_count counts every manifest
 * entry, so the host can tell the device holds files the build no longer has. */
#define MIK_CMD_DEPLOY_CHECKSUM_LIST 0x2F
/* KEEP for several files. Payload: repeated u16le name_len | name. Staged in
 * order; the first failure ends the batch and MIK_MSG_ERR names the file. */
#define MIK_CMD_DEPLOY_KEEP_MANY 0x30
/* Remove every file under the app filesystem root: the app, its staging and
 * rollback copies and all the app wrote. No payload. The host restarts the
 * device after it. */
#define MIK_CMD_DEPLOY_ERASE_ALL 0x31

#define MIK_CMD_CONFIG_LIST 0x40
#define MIK_CMD_CONFIG_SET 0x41
#define MIK_CMD_CONFIG_DELETE 0x42
/* KV provisioning: write/delete a `mikro/kv/nvs` string value over serial
 * (stored as a CBOR text-string blob in the "mik.kv" namespace, the same
 * encoding the native kv module uses). Device provisioning state: deploys
 * never sync or clear it. */
#define MIK_CMD_KV_SET 0x43
#define MIK_CMD_KV_DELETE 0x44
/* Is the env var's stored value this one? Works for secrets, whose value is
 * never sent back. Payload: u16le key_len | key | u16le val_len | value.
 * Replies MIK_MSG_OK with u8 same; an absent variable is not the same. */
#define MIK_CMD_CONFIG_COMPARE 0x45
/* The commands MIK_HandleConfigCommand answers. */
static inline bool mik__is_config_command(uint8_t cmd_type) {
    return cmd_type >= MIK_CMD_CONFIG_LIST && cmd_type <= MIK_CMD_CONFIG_COMPARE;
}
/* Matter images only, no payload: runs matter.decommission() once Matter has started.
 * Replies MIK_MSG_OK (restarts seconds later), MIK_MSG_ERR "NotStarted", or MIK_MSG_ERR with
 * why the provisioned code could not be erased; other images do not answer. */
#define MIK_CMD_MATTER_DECOMMISSION 0x50

/* Env entry flags */
#define MIK_ENV_FLAG_SECRET 0x01


