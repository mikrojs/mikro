
#pragma once

#include <mikrojs/cutils_wrap.h>
#include <quickjs.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

struct AssertionInfo {
    const char* file_line;  // filename:line
    const char* message;
};

/* Base name only: __FILE__ would put the build machine's absolute path in flash at every
 * call site. */
#ifdef __FILE_NAME__
#define MIK__FILE_NAME __FILE_NAME__
#else
#define MIK__FILE_NAME __FILE__
#endif

#define ERROR_AND_ABORT(expr)                                                                     \
    do {                                                                                          \
        static const struct AssertionInfo args = {MIK__FILE_NAME ":" STRINGIFY(__LINE__), #expr}; \
        mik_assert(args);                                                                         \
    } while (0)

#define MIK__LIKELY(expr) __builtin_expect(!!(expr), 1)
#define MIK__UNLIKELY(expr) __builtin_expect(!!(expr), 0)

#define STRINGIFY_(x) #x
#define STRINGIFY(x) STRINGIFY_(x)

#define CHECK(expr)                   \
    do {                              \
        if (MIK__UNLIKELY(!(expr))) { \
            ERROR_AND_ABORT(expr);    \
        }                             \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))
#define CHECK_GE(a, b) CHECK((a) >= (b))
#define CHECK_GT(a, b) CHECK((a) > (b))
#define CHECK_LE(a, b) CHECK((a) <= (b))
#define CHECK_LT(a, b) CHECK((a) < (b))
#define CHECK_NE(a, b) CHECK((a) != (b))
#define CHECK_NULL(val) CHECK((val) == NULL)
#define CHECK_NOT_NULL(val) CHECK((val) != NULL)

void mik_assert(const struct AssertionInfo info);

/* A native allocation (malloc, new, FreeRTOS object) failed. Prints the site,
 * schedules the onPanic restart via MIK_Stop and throws the pre-built
 * uncatchable OOM error. Returns JS_EXCEPTION; the caller must unwind at once. */
JSValue mik__panic_oom(JSContext* ctx, const char* where);

/* Same, before a runtime exists: restarts at once. */
[[noreturn]] void mik__panic_oom_boot(const char* where);

#define MIK_CONST(x) JS_PROP_INT32_DEF(#x, x, JS_PROP_ENUMERABLE)
#define MIK_CONST2(name, val) JS_PROP_INT32_DEF(name, val, JS_PROP_ENUMERABLE)
#define MIK_CFUNC_DEF(name, length, func1)                             \
    {                                                                  \
        name, JS_PROP_C_W_E, JS_DEF_CFUNC, 0, {                        \
            .func = { length, JS_CFUNC_generic, {.generic = (func1)} } \
        }                                                              \
    }
#define MIK_CFUNC_MAGIC_DEF(name, length, func1, magic)                            \
    {                                                                              \
        name, JS_PROP_C_W_E, JS_DEF_CFUNC, magic, {                                \
            .func = { length, JS_CFUNC_generic_magic, {.generic_magic = (func1)} } \
        }                                                                          \
    }
#define MIK_CGETSET_DEF(name, fgetter, fsetter)                                     \
    {                                                                               \
        name, JS_PROP_C_W_E, JS_DEF_CGETSET, 0, {                                   \
            .getset = {.get = {.getter = (fgetter)}, .set = {.setter = (fsetter)} } \
        }                                                                           \
    }

void mik_call_handler(JSContext* ctx, JSValue func, int argc, JSValue* argv);
/* Print one always-visible error line the way console.error does: an error
 * frame in protocol mode, stderr otherwise. platform->log is filtered per
 * tag on the device and silent by default, so lines that precede a reboot
 * (watchdog lines, panic actions) go through here instead. */
void mik__print_error_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* The same as a plain console.log line. */
void mik__print_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* The Symbol.asyncIterator atom; quickjs.h does not expose the well-known
 * symbols. The caller frees it with JS_FreeAtom. */
JSAtom mik__async_iterator_atom(JSContext* ctx);
/* Prints "<owner> <id>: <call> after end(); the handle no longer owns the <resource>"
 * once per handle; `warned` is the handle's flag. */
void mik__warn_after_end(bool* warned, const char* owner, int id, const char* call,
                         const char* resource);

/* Argument readers for handle factories and methods. Each returns -1 with a
 * TypeError pending: an integer rejects NaN and fractions (a number accepts
 * both), a missing optional value leaves *out unchanged, and options may be
 * undefined unless required. */
[[nodiscard]] int mik__to_int_arg(JSContext* ctx, JSValueConst v, const char* name, int32_t* out);
[[nodiscard]] int mik__to_number_arg(JSContext* ctx, JSValueConst v, const char* name, double* out);
/* Reads a Uint8Array (or ArrayBuffer) without copying; returns nullptr with a
 * TypeError pending. */
uint8_t* mik__bytes_arg(JSContext* ctx, JSValueConst v, const char* name, size_t* len);
[[nodiscard]] int mik__options_arg(JSContext* ctx, int argc, JSValueConst* argv, int index,
                                   bool required, JSValueConst* out);
[[nodiscard]] int mik__int_option(JSContext* ctx, JSValueConst options, const char* name,
                                  bool required, int32_t* out);
[[nodiscard]] int mik__number_option(JSContext* ctx, JSValueConst options, const char* name,
                                     bool required, double* out);
[[nodiscard]] int mik__bool_option(JSContext* ctx, JSValueConst options, const char* name,
                                   bool* out);
void mik_dump_error(JSContext* ctx);
void mik_dump_error1(JSContext* ctx, JSValue exception_val);

typedef struct {
    JSValue p;
    JSValue rfuncs[2];
} MIKPromise;

[[nodiscard]] JSValue MIK_InitPromise(JSContext* ctx, MIKPromise* p);
bool MIK_IsPromisePending(JSContext* ctx, MIKPromise* p);
void MIK_FreePromise(JSContext* ctx, MIKPromise* p);
void MIK_FreePromiseRT(JSRuntime* rt, MIKPromise* p);
void MIK_ClearPromise(JSContext* ctx, MIKPromise* p);
void MIK_SettlePromise(JSContext* ctx, MIKPromise* p, bool is_reject, int argc, JSValue* argv);
void MIK_ResolvePromise(JSContext* ctx, MIKPromise* p, int argc, JSValue* argv);
void MIK_RejectPromise(JSContext* ctx, MIKPromise* p, int argc, JSValue* argv);
[[nodiscard]] JSValue MIK_NewResolvedPromise(JSContext* ctx, int argc, JSValue* argv);
[[nodiscard]] JSValue MIK_NewRejectedPromise(JSContext* ctx, int argc, JSValue* argv);

/* A Uint8Array over `data` (js_malloc'd). Takes ownership of `data`, also on failure. */
JSValue MIK_NewUint8Array(JSContext* ctx, uint8_t* data, size_t size);

#define MIK_THROW_ARG_ERR(ctx, argno, expected) \
    JS_ThrowTypeError(ctx, "expected argument %d to be %s", (argno) + 1, expected)
#define MIK_CHECK_ARG_RET(ctx, check, argno, expected)  \
    if (!(check)) {                                     \
        return MIK_THROW_ARG_ERR(ctx, argno, expected); \
    }

void mik_dbuf_init(JSContext* ctx, DynBuf* s);

/* ── Native result helpers ───────────────────────────────────────── */
/* Return {ok: true, value: <val>} or {ok: true} (void)
 * or     {ok: false, error: {code: 0x8xxx, message: "...", errno?: 0x...}}
 * or     {ok: false, error: {name: "VariantName", message: "..."}} (named variant)
 * or     {ok: false, error: {name: "VariantName"}} (tag-only variant)
 *
 * Implemented in mik_result.cpp.  The returned objects have the shared
 * Result prototype installed, so user code can chain .map/.match/etc.
 *
 * The `_named` / `_tag` forms produce error objects the JS layer can use
 * directly without a code-to-variant remap — keeps mikrojs/X wrappers as
 * pure re-exports of native:X. */

[[nodiscard]] JSValue mik__result_ok(JSContext* ctx, JSValue value);
[[nodiscard]] JSValue mik__result_ok_void(JSContext* ctx);
[[nodiscard]] JSValue mik__result_err(JSContext* ctx, int code, int platform_errno, const char* fmt,
                                      ...) __attribute__((format(printf, 4, 5)));
[[nodiscard]] JSValue mik__result_err_named(JSContext* ctx, const char* name, const char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
[[nodiscard]] JSValue mik__result_err_tag(JSContext* ctx, const char* name);
/* Wrap an already-built error object (any shape) in a Result. Caller passes
 * ownership of `error_obj`. For variants with extra fields beyond
 * {name, message} — path, code, limit, etc. */
[[nodiscard]] JSValue mik__result_err_obj(JSContext* ctx, JSValue error_obj);
/* Throw a PanicError, for a failure with no Result to return. Use it for
 * hardware failures instead of JS_ThrowInternalError, which means the engine
 * itself is in a bad state and which JS code cannot catch. */
JSValue mik__throw_panic(JSContext* ctx, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

#ifdef __cplusplus
#include <new>      // std::nothrow
#include <utility>  // std::forward

/* new T(args...), or nullptr after mik__panic_oom(ctx, where). */
template <typename T, typename... Args>
[[nodiscard]] T* mik_new(JSContext* ctx, const char* where, Args&&... args) {
    T* p = new (std::nothrow) T(std::forward<Args>(args)...);
    if (!p) mik__panic_oom(ctx, where);
    return p;
}
#endif
