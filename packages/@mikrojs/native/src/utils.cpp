#include "mikrojs/utils.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/value.h"

JSValue mik_new_error(JSContext* ctx, int err) {
    JSValue obj = JS_NewError(ctx);
    JS_DefinePropertyValueStr(ctx, obj, "message", JS_NewString(ctx, strerror(err)),
                              JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, obj, "errno", JS_NewInt32(ctx, err), JS_PROP_C_W_E);
    return obj;
}

JSValue mik_throw_errno(JSContext* ctx, int err) {
    return JS_Throw(ctx, mik_new_error(ctx, err));
}

void mik_assert(const struct AssertionInfo info) {
    fprintf(stderr, "%s Assertion '%s' failed\n", info.file_line, info.message);
    fflush(stderr);
    abort();
}

JSValue mik__panic_oom(JSContext* ctx, const char* where) {
    mik__print_error_line("[panic] out of memory (%s)", where);
    MIKRuntime* rt = MIK_GetRuntime(ctx);
    if (rt) MIK_Stop(rt);
    /* QuickJS throws null when the heap can't hold a new Error. */
    if (rt && JS_IsObject(rt->oom_error)) return JS_Throw(ctx, JS_DupValue(ctx, rt->oom_error));
    return JS_ThrowOutOfMemory(ctx);
}

void mik__panic_oom_boot(const char* where) {
    mik__print_error_line("[panic] out of memory (%s): restarting", where);
    MIK_GetPlatform()->restart();
    abort(); /* restart() does not return */
}

static void mik_dump_obj(JSContext* ctx, FILE* f, JSValue val) {
    const char* str = JS_ToCString(ctx, val);
    if (str) {
        fprintf(f, "%s\n", str);
        JS_FreeCString(ctx, str);
    } else {
        fprintf(f, "[exception]\n");
    }
}

static void mik__vprint_line(bool error, const char* fmt, va_list args) {
    char buf[256];
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, args);
    if (n < 0) return;
    size_t len = (size_t)n;
    /* vsnprintf wrote at most sizeof(buf) - 3 chars plus a NUL. */
    if (len > sizeof(buf) - 3) len = sizeof(buf) - 3;
    if (mik__repl_is_protocol_mode()) {
        mik__repl_proto_send_output(error ? MIK_MSG_ERROR : MIK_MSG_LOG, buf, len);
        return;
    }
    buf[len++] = '\r';
    buf[len++] = '\n';
    if (error) {
        MIK_GetPlatform()->stderr_write(buf, len);
    } else {
        MIK_GetPlatform()->stdout_write(buf, len);
    }
}

void mik__print_error_line(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    mik__vprint_line(true, fmt, args);
    va_end(args);
}

void mik__print_line(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    mik__vprint_line(false, fmt, args);
    va_end(args);
}

JSAtom mik__async_iterator_atom(JSContext* ctx) {
    MIKValue g(ctx, JS_GetGlobalObject(ctx));
    MIKValue sym_ctor(ctx, JS_GetPropertyStr(ctx, g.get(), "Symbol"));
    MIKValue sym(ctx, JS_GetPropertyStr(ctx, sym_ctor.get(), "asyncIterator"));
    return JS_ValueToAtom(ctx, sym.get());
}

void mik__warn_after_end(bool* warned, const char* owner, int id, const char* call,
                         const char* resource) {
    if (*warned) return;
    *warned = true;
    mik__print_error_line("%s %d: %s after end(); the handle no longer owns the %s", owner, id,
                          call, resource);
}

int mik__to_int_arg(JSContext* ctx, JSValueConst v, const char* name, int32_t* out) {
    double d = 0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || trunc(d) != d || fabs(d) > INT32_MAX) {
        /* Reject NaN and fractions instead of truncating them. */
        JS_ThrowTypeError(ctx, "%s must be an integer", name);
        return -1;
    }
    *out = (int32_t)d;
    return 0;
}

int mik__to_number_arg(JSContext* ctx, JSValueConst v, const char* name, double* out) {
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, out, v)) {
        JS_ThrowTypeError(ctx, "%s must be a number", name);
        return -1;
    }
    return 0;
}

uint8_t* mik__bytes_arg(JSContext* ctx, JSValueConst v, const char* name, size_t* len) {
    size_t offset, elem_size, buf_len;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &offset, len, &elem_size);
    uint8_t* data;
    if (!JS_IsException(ab)) {
        /* len keeps the view length; the full backing buffer goes to a
         * throwaway so a subarray view isn't over-read. */
        data = JS_GetArrayBuffer(ctx, &buf_len, ab);
        JS_FreeValue(ctx, ab);
        if (data) data += offset;
    } else {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        data = JS_GetArrayBuffer(ctx, len, v);
    }
    if (!data) JS_ThrowTypeError(ctx, "%s must be a Uint8Array", name);
    return data;
}

int mik__options_arg(JSContext* ctx, int argc, JSValueConst* argv, int index, bool required,
                     JSValueConst* out) {
    JSValueConst v = index < argc ? argv[index] : JS_UNDEFINED;
    if (JS_IsObject(v) || (!required && JS_IsUndefined(v))) {
        *out = v;
        return 0;
    }
    JS_ThrowTypeError(ctx, "options must be an object");
    return -1;
}

int mik__int_option(JSContext* ctx, JSValueConst options, const char* name, bool required,
                    int32_t* out) {
    if (JS_IsUndefined(options)) return required ? mik__to_int_arg(ctx, options, name, out) : 0;
    MIKValue v(ctx, JS_GetPropertyStr(ctx, options, name));
    if (JS_IsException(v.get())) return -1;
    int rc = 0;
    if (required || !JS_IsUndefined(v.get())) rc = mik__to_int_arg(ctx, v.get(), name, out);
    return rc;
}

int mik__number_option(JSContext* ctx, JSValueConst options, const char* name, bool required,
                       double* out) {
    if (JS_IsUndefined(options)) return required ? mik__to_number_arg(ctx, options, name, out) : 0;
    MIKValue v(ctx, JS_GetPropertyStr(ctx, options, name));
    if (JS_IsException(v.get())) return -1;
    int rc = 0;
    if (required || !JS_IsUndefined(v.get())) rc = mik__to_number_arg(ctx, v.get(), name, out);
    return rc;
}

int mik__bool_option(JSContext* ctx, JSValueConst options, const char* name, bool* out) {
    if (JS_IsUndefined(options)) return 0;
    MIKValue v(ctx, JS_GetPropertyStr(ctx, options, name));
    if (JS_IsException(v.get())) return -1;
    int rc = 0;
    if (JS_IsBool(v.get())) {
        *out = JS_ToBool(ctx, v.get());
    } else if (!JS_IsUndefined(v.get())) {
        JS_ThrowTypeError(ctx, "%s must be a boolean", name);
        rc = -1;
    }
    return rc;
}

void mik_dump_error(JSContext* ctx) {
    mik__watchdog_report_blocking(MIK_GetRuntime(ctx));
    MIKValue exception_val(ctx, JS_GetException(ctx));
    mik_dump_error1(ctx, exception_val.get());
}

void mik_dump_error1(JSContext* ctx, JSValue exception_val) {
    /* In REPL mode, use the colorized report path */
    if (MIK_IsReplActive()) {
        mik__report_uncaught(ctx, exception_val);
        return;
    }

    int is_error = JS_IsError(exception_val);
    mik_dump_obj(ctx, stderr, exception_val);
    if (is_error) {
        MIKValue val(ctx, JS_GetPropertyStr(ctx, exception_val, "stack"));
        if (!JS_IsUndefined(val.get())) {
            mik_dump_obj(ctx, stderr, val.get());
        }
    }
    fflush(stderr);
}

void mik_call_handler(JSContext* ctx, JSValue func, int argc, JSValue* argv) {
    JSValue ret, func1;
    /* 'func' might be destroyed when calling itself (if it frees the
       handler), so must take extra care */
    func1 = JS_DupValue(ctx, func);
    ret = JS_Call(ctx, func1, JS_UNDEFINED, argc, argv);
    JS_FreeValue(ctx, func1);
    if (JS_IsException(ret)) {
        mik_dump_error(ctx);
    }
    JS_FreeValue(ctx, ret);
}

JSValue MIK_InitPromise(JSContext* ctx, MIKPromise* p) {
    JSValue rfuncs[2];
    p->p = JS_NewPromiseCapability(ctx, rfuncs);
    if (JS_IsException(p->p)) {
        return JS_EXCEPTION;
    }
    p->rfuncs[0] = rfuncs[0];
    p->rfuncs[1] = rfuncs[1];
    return JS_DupValue(ctx, p->p);
}

bool MIK_IsPromisePending(JSContext* ctx, MIKPromise* p) { return !JS_IsUndefined(p->p); }

void MIK_FreePromise(JSContext* ctx, MIKPromise* p) {
    JS_FreeValue(ctx, p->rfuncs[0]);
    JS_FreeValue(ctx, p->rfuncs[1]);
    JS_FreeValue(ctx, p->p);
}

void MIK_FreePromiseRT(JSRuntime* rt, MIKPromise* p) {
    JS_FreeValueRT(rt, p->rfuncs[0]);
    JS_FreeValueRT(rt, p->rfuncs[1]);
    JS_FreeValueRT(rt, p->p);
}

void MIK_ClearPromise(JSContext* ctx, MIKPromise* p) {
    p->p = JS_UNDEFINED;
    p->rfuncs[0] = JS_UNDEFINED;
    p->rfuncs[1] = JS_UNDEFINED;
}

void MIK_SettlePromise(JSContext* ctx, MIKPromise* p, bool is_reject, int argc, JSValue* argv) {
    JSValue ret = JS_Call(ctx, p->rfuncs[is_reject], JS_UNDEFINED, argc, argv);
    for (int i = 0; i < argc; i++) {
        JS_FreeValue(ctx, argv[i]);
    }
    if (JS_IsException(ret)) {
        mik_dump_error(ctx);
    }
    JS_FreeValue(ctx, ret);
    MIK_FreePromise(ctx, p);
}

void MIK_ResolvePromise(JSContext* ctx, MIKPromise* p, int argc, JSValue* argv) {
    MIK_SettlePromise(ctx, p, false, argc, argv);
}

void MIK_RejectPromise(JSContext* ctx, MIKPromise* p, int argc, JSValue* argv) {
    MIK_SettlePromise(ctx, p, true, argc, argv);
}

static inline JSValue mik__settled_promise(JSContext* ctx, bool is_reject, int argc,
                                           JSValue* argv) {
    JSValue promise, resolving_funcs[2], ret;

    promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        return JS_EXCEPTION;
    }

    ret = JS_Call(ctx, resolving_funcs[is_reject], JS_UNDEFINED, argc, argv);

    for (int i = 0; i < argc; i++) {
        JS_FreeValue(ctx, argv[i]);
    }
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, resolving_funcs[0]);
    JS_FreeValue(ctx, resolving_funcs[1]);

    return promise;
}

JSValue MIK_NewResolvedPromise(JSContext* ctx, int argc, JSValue* argv) {
    return mik__settled_promise(ctx, false, argc, argv);
}

JSValue MIK_NewRejectedPromise(JSContext* ctx, int argc, JSValue* argv) {
    return mik__settled_promise(ctx, true, argc, argv);
}

/* Backing-store hook for owned buffers: size 0 means free. A non-zero size
 * services ArrayBuffer.prototype.transfer(), which relocates even
 * fixed-length buffers. Every buffer handed to this hook is js_malloc'd. */
static void* mik__buf_realloc(JSRuntime* rt, void* opaque, void* ptr, size_t size) {
    if (size == 0) {
        js_free_rt(rt, ptr);
        return NULL;
    }
    return js_realloc_rt(rt, ptr, size);
}

JSValue MIK_NewUint8Array(JSContext* ctx, uint8_t* data, size_t size) {
    /* JS_NewUint8Array leaks `data` when the ArrayBuffer object cannot be
     * allocated. Once JS_NewArrayBuffer succeeds, the buffer owns `data`. */
    MIKValue ab(ctx, JS_NewArrayBuffer(ctx, data, size, 0, mik__buf_realloc, NULL, false));
    if (JS_IsException(ab.get())) {
        js_free(ctx, data);
        return JS_EXCEPTION;
    }
    /* Before quickjs-ng 0.17.0, JS_NewTypedArray reads argv[1] and argv[2]
     * whatever argc says, so pass all three. */
    JSValueConst args[3] = {ab.get(), JS_UNDEFINED, JS_UNDEFINED};
    return JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
}

void mik_dbuf_init(JSContext* ctx, DynBuf* s) {
    dbuf_init2(s, JS_GetRuntime(ctx), (DynBufReallocFunc*)js_realloc_rt);
}
