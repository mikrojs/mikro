
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "mikrojs/mikrojs.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "mikrojs/value.h"

/* Init callback for value modules: sets the default export from private value */
static int mik__value_module_init(JSContext* ctx, JSModuleDef* m) {
    JSValue val = JS_GetModulePrivateValue(ctx, m);
    JS_SetModuleExport(ctx, m, "default", val);
    return 0;
}

/* A module whose default export is `val` (consumed). */
static JSModuleDef* mik__new_value_module(JSContext* ctx, const char* module_name, JSValue val) {
    MIKValue owned(ctx, val);
    if (JS_IsException(val)) return NULL;
    JSModuleDef* m = JS_NewCModule(ctx, module_name, mik__value_module_init);
    if (!m) return NULL;
    JS_AddModuleExport(ctx, m, "default");
    JS_SetModulePrivateValue(ctx, m, owned.release());
    return m;
}

/*
 * Load a .bjson file and create a module with the deserialized value as default export.
 */
static JSModuleDef* mik__load_bjson_module(JSContext* ctx, const char* module_name,
                                           const char* bjson_path) {
    DynBuf dbuf;
    mik_dbuf_init(ctx, &dbuf);
    if (mik__load_file(ctx, &dbuf, bjson_path) != 0) {
        dbuf_free(&dbuf);
        JS_ThrowTypeError(ctx, "Failed to resolve module specifier '%s'", module_name);
        return NULL;
    }
    JSValue val = JS_ReadObject(ctx, dbuf.buf, dbuf.size, 0);
    dbuf_free(&dbuf);
    return mik__new_value_module(ctx, module_name, val);
}

/*
 * Load a pre-compiled bytecode module (.bjs) from a filesystem path.
 * Handles file I/O, deserialization, module resolution, and import.meta setup.
 */
static JSModuleDef* mik__load_bjs_module(JSContext* ctx, const char* module_name,
                                         const char* bjs_path) {
    DynBuf dbuf;
    mik_dbuf_init(ctx, &dbuf);
    if (mik__load_file(ctx, &dbuf, bjs_path) != 0) {
        dbuf_free(&dbuf);
        JS_ThrowTypeError(ctx, "Failed to resolve module specifier '%s'", module_name);
        return NULL;
    }
    MIKValue func_val(ctx, JS_ReadObject(ctx, dbuf.buf, dbuf.size, JS_READ_OBJ_BYTECODE));
    dbuf_free(&dbuf);
    if (JS_IsException(func_val.get())) {
        return NULL;
    }
    /* No JS_ResolveModule here: this runs inside the module loader, and its
     * failure path frees every unresolved module in the context — including
     * a partially-read parent an outer JS_ReadModule frame still holds. The
     * root resolve covers loader-returned modules. */
    if (js_module_set_import_meta(ctx, func_val.get(), true, false) < 0) {
        return NULL;
    }
    return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val.get()));
}

/* Load a module from the filesystem. Heap-allocates path buffers to keep
 * the stack frame small during recursive .bjs deserialization. */
static JSModuleDef* mik_module_load_from_fs(JSContext* ctx, const char* module_name) {
    DynBuf dbuf;

    char* fs_path = static_cast<char*>(js_malloc(ctx, PATH_MAX));
    if (!fs_path) return NULL;
    mik__resolve_fs_path(ctx, module_name, fs_path, PATH_MAX);

    /* Prefer pre-compiled bytecode (.bjs) over source (.js) when available */
    if (js__has_suffix(module_name, ".js")) {
        size_t len = strlen(fs_path);
        char* bjs_path = static_cast<char*>(js_malloc(ctx, len + 2));
        if (bjs_path) {
            memcpy(bjs_path, fs_path, len - 3);
            strcpy(bjs_path + len - 3, ".bjs");
            struct stat st;
            bool found = stat(bjs_path, &st) == 0;
            if (found) {
                js_free(ctx, fs_path);
                JSModuleDef* result = mik__load_bjs_module(ctx, module_name, bjs_path);
                js_free(ctx, bjs_path);
                return result;
            }
            js_free(ctx, bjs_path);
        }
    }

    /* Pre-compiled bytecode modules (.bjs) — compiled on host via qjsc -b */
    if (js__has_suffix(module_name, ".bjs")) {
        JSModuleDef* result = mik__load_bjs_module(ctx, module_name, fs_path);
        js_free(ctx, fs_path);
        return result;
    }

    /* Prefer pre-compiled bjson over source .json when available */
    if (js__has_suffix(module_name, ".json")) {
        size_t len = strlen(fs_path);
        char* bjson_path = static_cast<char*>(js_malloc(ctx, len + 2));
        if (bjson_path) {
            memcpy(bjson_path, fs_path, len - 5);
            strcpy(bjson_path + len - 5, ".bjson");
            struct stat st;
            bool found = stat(bjson_path, &st) == 0;
            if (found) {
                js_free(ctx, fs_path);
                JSModuleDef* result = mik__load_bjson_module(ctx, module_name, bjson_path);
                js_free(ctx, bjson_path);
                return result;
            }
            js_free(ctx, bjson_path);
        }
    }

    /* Direct .bjson import */
    if (js__has_suffix(module_name, ".bjson")) {
        JSModuleDef* result = mik__load_bjson_module(ctx, module_name, fs_path);
        js_free(ctx, fs_path);
        return result;
    }

    mik_dbuf_init(ctx, &dbuf);

    int is_json = js__has_suffix(module_name, ".json");
    int is_txt = js__has_suffix(module_name, ".txt");

    if (mik__load_file(ctx, &dbuf, fs_path) != 0) {
        js_free(ctx, fs_path);
        dbuf_free(&dbuf);
        JS_ThrowTypeError(ctx, "Failed to resolve module specifier '%s'", module_name);
        return NULL;
    }
    js_free(ctx, fs_path);

    /* Add null termination, required by JS_Eval and JS_ParseJSON. */
    dbuf_putc(&dbuf, '\0');

    /* JSON and text imports default-export the content as-is. */
    if (is_json || is_txt) {
        const char* buf = (const char*)dbuf.buf;
        size_t len = dbuf.size - 1;
        JSValue val = is_json ? JS_ParseJSON(ctx, buf, len, module_name)
                              : JS_NewStringLen(ctx, buf, len);
        dbuf_free(&dbuf);
        return mik__new_value_module(ctx, module_name, val);
    }

    /* Run preprocessor on source files (e.g. TypeScript type stripping) */
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    char* pp_source = NULL;
    size_t pp_len = 0;
    if (mik_rt && mik_rt->preprocess_fn) {
        pp_source = mik_rt->preprocess_fn(module_name, (char*)dbuf.buf, dbuf.size - 1, &pp_len,
                                          mik_rt->preprocess_opaque);
        if (!pp_source && JS_HasException(ctx)) {
            dbuf_free(&dbuf);
            return NULL;
        }
    }

    const char* eval_source = pp_source ? pp_source : (char*)dbuf.buf;
    size_t eval_len = pp_source ? pp_len : dbuf.size - 1;

    /* compile JS the module */
    MIKValue func_val(ctx, JS_Eval(ctx, eval_source, eval_len, module_name,
                                   JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY));
    free(pp_source);
    dbuf_free(&dbuf);
    if (JS_IsException(func_val.get())) {
        return NULL;
    }

    if (js_module_set_import_meta(ctx, func_val.get(), true, false) < 0) {
        return NULL;
    }
    /* the module is already referenced, so we must free it */
    return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val.get()));
}

/* mikro/ota/client and mikro/ota: both are exports of native:mikro/ota_client.
 * Read through the loader so a virtual module (the sim's stub) wins on the
 * host. They live here because mik_ota_client_module.cpp is not part of the
 * host library. */
static JSValue ota_client_export(JSContext* ctx, JSValueConst ns, const char* name) {
    JSValue fn = JS_GetPropertyStr(ctx, ns, name);
    if (JS_IsUndefined(fn)) {
        return JS_ThrowReferenceError(ctx, "native:mikro/ota_client has no export '%s'", name);
    }
    return fn;
}

/* `check` and `watch`; the other exports are the policy surface behind mikro/ota. */
static int ota_client_module_init(JSContext* ctx, JSModuleDef* m) {
    MIKValue ns(ctx,
                mik__load_module_ns(ctx, "mikro/ota/client", "native:mikro/ota_client", true));
    if (JS_IsException(ns.get())) return -1;
    static const char* const names[] = {"check", "watch"};
    for (const char* name : names) {
        MIKValue fn(ctx, ota_client_export(ctx, ns.get(), name));
        if (JS_IsException(fn.get())) return -1;
        JS_SetModuleExport(ctx, m, name, fn.release());
    }
    return 0;
}

static JSModuleDef* ota_client_load(JSContext* ctx) {
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/ota/client", ota_client_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "check");
    JS_AddModuleExport(ctx, m, "watch");
    return m;
}

/* `ota`: the C policy (src/mik_ota_policy.cpp) as one object, for an app that
 * talks to its own registry. */
static int ota_module_init(JSContext* ctx, JSModuleDef* m) {
    MIKValue ns(ctx, mik__load_module_ns(ctx, "mikro/ota", "native:mikro/ota_client", true));
    if (JS_IsException(ns.get())) return -1;
    MIKValue ota(ctx, JS_NewObject(ctx));
    if (JS_IsException(ota.get())) return -1;
    /* The order of interface Ota in runtime/ota/types.ts, which Object.keys(ota) follows. */
    static const char* const names[] = {"reconcile", "applyOffer", "confirm", "revert", "bearer",
                                        "registry",  "config",     "decline", "report", "settle"};
    for (const char* name : names) {
        MIKValue fn(ctx, ota_client_export(ctx, ns.get(), name));
        if (JS_IsException(fn.get())) return -1;
        if (JS_SetPropertyStr(ctx, ota.get(), name, fn.release()) < 0) return -1;
    }
    JS_SetModuleExport(ctx, m, "ota", ota.release());
    return 0;
}

static JSModuleDef* ota_load(JSContext* ctx) {
    JSModuleDef* m = JS_NewCModule(ctx, "mikro/ota", ota_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "ota");
    return m;
}

/* The mikro/ modules served from C. `needs` is the native module the C layer
 * loads on import; a build without it (no WiFi, the host library) can't load
 * the module. The bytecode table carries the same for its modules.
 * mikro/ota/client needs native:mikro/http instead: every build registers
 * native:mikro/ota_client for mikro/ota, but only one with HTTP can fetch. */
static const struct {
    const char* name;
    JSModuleDef* (*load)(JSContext* ctx);
    const char* needs;
} c_modules[] = {
    {"mikro/cbor", mik__cbor_load, nullptr},
    {"mikro/env", mik__env_load, nullptr},
    {"mikro/http/helpers", mik__http_helpers_load, nullptr},
    {"mikro/http/request", mik__http_request_load, "native:mikro/http"},
    {"mikro/observable/operators", mik__observable_operators_load, nullptr},
    {"mikro/ota", ota_load, "native:mikro/ota_client"},
    {"mikro/ota/client", ota_client_load, "native:mikro/http"},
    {"mikro/test", mik__test_load, nullptr},
    {"mikro/watchdog", mik__watchdog_load, nullptr},
    {"mikro/wifi", mik__wifi_client_load, "native:mikro/wifi"},
};

void mik__throw_builtin_load_error(JSContext* ctx, const char* name) {
    /* No exception: not in this build. Probe with JS_HasException; quickjs-ng
     * returns JS_UNINITIALIZED from an empty exception slot. A null exception
     * is QuickJS failing to allocate the Error, so out of memory. */
    if (!JS_HasException(ctx)) {
        JS_ThrowTypeError(ctx, "Failed to resolve module specifier '%s'", name);
        return;
    }
    JSValue exc = JS_GetException(ctx);
    if (JS_IsNull(exc)) {
        mik__panic_oom(ctx, "loading builtin module");
    } else {
        JS_Throw(ctx, exc);
    }
}

static JSModuleDef* mik_module_loader_inner(JSContext* ctx, const char* module_name,
                                            void* opaque) {
    static const char mikro_prefix[] = "mikro/";

    /* Virtual modules take priority over builtins — allows host-side JS to
     * override any native:* C module (e.g. mocking device modules for dev). */
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik_rt) {
        auto it = mik_rt->virtual_modules.find(module_name);
        if (it != mik_rt->virtual_modules.end()) {
            MIKValue func_val(ctx, JS_Eval(ctx, it->second.c_str(), it->second.size(),
                                           module_name,
                                           JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY));
            if (JS_IsException(func_val.get())) {
                return NULL;
            }
            return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val.get()));
        }
    }

    /* Lazy init: check the global native module registry for native:* modules.
     * These are registered via MIK_REGISTER_MODULE() at link time but only
     * initialized on first import. */
    if (strncmp("native:", module_name, 7) == 0) {
        for (mik_module_desc_t* d = mik__module_registry_head; d != nullptr; d = d->next) {
            if (strcmp(d->name, module_name) == 0) {
                JSModuleDef* lazy_m = d->init(ctx);
                if (lazy_m && mik_rt && (d->consume || d->destroy)) {
                    MIK_RegisterLoopConsumer(mik_rt, d->consume, d->destroy);
                }
                return lazy_m;
            }
        }
        /* Native module not found — this is a device-only module that isn't
         * available in the current build (e.g. running on desktop). Same
         * wording as every other unresolvable specifier (and browsers). */
        JS_ThrowTypeError(ctx, "Failed to resolve module specifier '%s'", module_name);
        return nullptr;
    }

    if (strncmp(mikro_prefix, module_name, strlen(mikro_prefix)) == 0) {
        /* C-backed mikro-prefixed modules. Resolved here — after the
         * virtual-module check, before bytecode builtins — so
         * MIK_RegisterVirtualModule keeps documented precedence and runtimes
         * that never import them pay nothing. */
        for (const auto& cm : c_modules) {
            if (strcmp(cm.name, module_name) == 0) return cm.load(ctx);
        }
        /* Platform C modules registered under their public name (mikro/gpio on ESP-IDF). */
        for (mik_module_desc_t* d = mik__module_registry_head; d != nullptr; d = d->next) {
            if (strcmp(d->name, module_name) == 0) {
                JSModuleDef* reg_m = d->init(ctx);
                if (reg_m && mik_rt && (d->consume || d->destroy)) {
                    MIK_RegisterLoopConsumer(mik_rt, d->consume, d->destroy);
                }
                return reg_m;
            }
        }
        JSModuleDef* builtin_m = mik__load_builtin(ctx, module_name);
        if (builtin_m) return builtin_m;
        mik__throw_builtin_load_error(ctx, module_name);
        return NULL;
    }

    /* Package C modules registered under their public import specifier
     * (MIK_REGISTER_PUBLIC_MODULE, e.g. "@mikrojs/drivers/sh8601"). Filesystem
     * modules are named by path, so a bare name can only be one of these. */
    if (module_name[0] != '/' && module_name[0] != '.') {
        for (mik_module_desc_t* d = mik__module_registry_head; d != nullptr; d = d->next) {
            if (strcmp(d->name, module_name) == 0) {
                JSModuleDef* pkg_m = d->init(ctx);
                if (pkg_m && mik_rt && (d->consume || d->destroy)) {
                    MIK_RegisterLoopConsumer(mik_rt, d->consume, d->destroy);
                }
                return pkg_m;
            }
        }
    }

    return mik_module_load_from_fs(ctx, module_name);
}

JSModuleDef* mik_module_loader(JSContext* ctx, const char* module_name, void* opaque) {
    /* Optional trace log for diagnosing module-load failures. When
     * MIK_DEBUG_MODULES is set in the environment, every module load
     * attempt is logged to stderr along with the outcome. Useful when
     * tracking down "Error: null" issues where a loader path returns
     * NULL without setting a proper JS exception. */
    static const char* debug_env = getenv("MIK_DEBUG_MODULES");
    bool debug = debug_env != nullptr && debug_env[0] != '\0';
    if (debug) {
        fprintf(stderr, "[mik-modules] load: %s\n", module_name);
        fflush(stderr);
    }

    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik_rt == nullptr || !mik_rt->profile_enabled) {
        JSModuleDef* result = mik_module_loader_inner(ctx, module_name, opaque);
        if (debug) {
            if (result == nullptr) {
                fprintf(stderr, "[mik-modules] FAIL: %s (exception=%s)\n", module_name,
                        JS_HasException(ctx) ? "set" : "NULL");
            } else {
                fprintf(stderr, "[mik-modules] ok:   %s\n", module_name);
            }
        }
        return result;
    }
    /* Profiling path: snapshot QuickJS malloc_size before and after the
     * inner loader runs, then record the *exclusive* delta — i.e. the
     * cost of loading THIS module's bytecode/source and resolving its
     * imports, not counting whatever its imports already contributed.
     *
     * Why exclusive: mik_module_loader is called recursively. When module
     * A imports B which imports C, the call tree is
     * loader(A) → inner(A) → loader(B) → inner(B) → loader(C) → ...
     * Subtracting children's deltas gives the cost of THIS module alone.
     *
     * Caveat: this measures the load/compilation cost, not the full
     * steady-state cost. Linking (import/export binding) and top-level
     * evaluation happen later inside JS_EvalFunction where we have no
     * per-module hook. The profile total will be lower than actual
     * QuickJS heap usage by the amount those phases allocate. */
    size_t entries_before = mik_rt->profile_entries.size();
    JSMemoryUsage before;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &before);
    JSModuleDef* m = mik_module_loader_inner(ctx, module_name, opaque);
    if (debug) {
        if (m == nullptr) {
            fprintf(stderr, "[mik-modules] FAIL: %s (exception=%s)\n", module_name,
                    JS_HasException(ctx) ? "set" : "NULL");
        } else {
            fprintf(stderr, "[mik-modules] ok:   %s\n", module_name);
        }
    }
    JSMemoryUsage after;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &after);

    size_t total_delta = after.malloc_size > before.malloc_size
                             ? (size_t)(after.malloc_size - before.malloc_size)
                             : 0;
    size_t children_delta = 0;
    for (size_t i = entries_before; i < mik_rt->profile_entries.size(); i++) {
        children_delta += mik_rt->profile_entries[i].delta_bytes;
    }
    size_t exclusive_delta = total_delta > children_delta ? total_delta - children_delta : 0;

    MIKProfileEntry entry = {};
    size_t name_len = strlen(module_name);
    if (name_len >= MIK_PROFILE_NAME_MAX) {
        name_len = MIK_PROFILE_NAME_MAX - 1;
    }
    memcpy(entry.name, module_name, name_len);
    entry.name[name_len] = '\0';
    entry.delta_bytes = exclusive_delta;
    entry.order = mik_rt->profile_entries.size();
    if (mik_rt->profile_entries.size() < mik_rt->profile_entries.capacity()) {
        mik_rt->profile_entries.push_back(entry);
    }
    return m;
}

#define MIK__PATHSEP_POSIX '/'
#define MIK__PATHSEP '/'
#define MIK__PATHSEP_STR "/"

int js_module_set_import_meta(JSContext* ctx, JSValue func_val, bool use_realpath, bool is_main) {
    JSModuleDef* m;
    char buf[PATH_MAX + 16];
    JSAtom module_name_atom;
    const char* module_name;
    int len;

    CHECK_EQ(JS_VALUE_GET_TAG(func_val), JS_TAG_MODULE);
    m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val));

    module_name_atom = JS_GetModuleName(ctx, m);
    module_name = JS_AtomToCString(ctx, module_name_atom);
    JS_FreeAtom(ctx, module_name_atom);
    if (!module_name) {
        return -1;
    }

    if (use_realpath) {
        /* On LittleFS paths are already absolute, so construct file:// URL directly.
         * A rooted module name is relative to the app dir; the url and paths carry
         * the dir, so they work as JS fs paths. */
        MIKRuntime* rt = MIK_GetRuntime(ctx);
        const char* app_dir =
            rt && rt->app_dir && module_name[0] == MIK__PATHSEP ? rt->app_dir : "";
        len = snprintf(buf, sizeof(buf), "file://%s%s", app_dir, module_name);
    } else {
        len = snprintf(buf, sizeof(buf), "%s", module_name);
    }
    if (len < 0 || static_cast<size_t>(len) >= sizeof(buf)) {
        JS_ThrowRangeError(ctx, "module path too long: %s", module_name);
        JS_FreeCString(ctx, module_name);
        return -1;
    }

    JS_FreeCString(ctx, module_name);

    MIKValue meta_obj(ctx, JS_GetImportMeta(ctx, m));
    if (JS_IsException(meta_obj.get())) {
        return -1;
    }
    JS_DefinePropertyValueStr(ctx, meta_obj.get(), "url", JS_NewString(ctx, buf),
                              JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, meta_obj.get(), "main", JS_NewBool(ctx, is_main),
                              JS_PROP_C_W_E);
    if (use_realpath) {
        /* Split the absolute path (after file://) at its last separator */
        const char* path = buf + 7;
        const char* sep = strrchr(path, MIK__PATHSEP);
        size_t dirname_len = sep ? static_cast<size_t>(sep - path) : 0;
        const char* basename = sep ? sep + 1 : path;
        JS_DefinePropertyValueStr(ctx, meta_obj.get(), "dirname",
                                  JS_NewStringLen(ctx, path, dirname_len), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, meta_obj.get(), "basename", JS_NewString(ctx, basename),
                                  JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, meta_obj.get(), "path", JS_NewString(ctx, path),
                                  JS_PROP_C_W_E);
    }
    /* Set import.meta.env from cached frozen env object. */
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik_rt && !JS_IsUndefined(mik_rt->env_obj)) {
        JS_DefinePropertyValueStr(ctx, meta_obj.get(), "env",
                                  JS_DupValue(ctx, mik_rt->env_obj), JS_PROP_C_W_E);
    }

    return 0;
}

/*
 * Resolve an export condition value to a string path.
 * Handles: string literals, and objects with "import" / "default" / "native"
 * conditions. A native module's "default" is JavaScript for hosts (tests, the
 * simulator), so it wins; "native" last names the C/C++ source of a module
 * without one, which is reported as missing from the firmware. A device never
 * gets a native module's package files: the CLI keeps the import external.
 */
static const char* mik__resolve_export_condition(JSContext* ctx, JSValue exp) {
    if (JS_IsString(exp)) {
        return JS_ToCString(ctx, exp);
    }
    if (!JS_IsObject(exp)) {
        return NULL;
    }
    static const char* conditions[] = {"import", "default", "native"};
    for (size_t i = 0; i < countof(conditions); i++) {
        MIKValue val(ctx, JS_GetPropertyStr(ctx, exp, conditions[i]));
        if (!JS_IsUndefined(val.get()) && !JS_IsException(val.get())) {
            return mik__resolve_export_condition(ctx, val.get());
        }
    }
    return NULL;
}

/*
 * Given a parsed package.json (as JSValue) and a subpath (e.g. "." or "./utils"),
 * resolve the entry point file path relative to the package directory.
 *
 * TODO: check publishConfig.exports before exports
 */
/* Copy a JS_ToCString result into a js_malloc'd buffer, so every return
 * from mik__resolve_pkg_entry uses one allocator — the "./index.js"
 * fallback has no JSString to borrow, and mixing JS_FreeCString with
 * js_strdup'd pointers walks back to a fake string header. */
static char* mik__dup_cstring(JSContext* ctx, const char* cstr) {
    if (!cstr) return NULL;
    char* copy = js_strdup(ctx, cstr);
    JS_FreeCString(ctx, cstr);
    return copy;
}

/* Returns a js_malloc'd entry path (caller frees with js_free), or NULL. */
static char* mik__resolve_pkg_entry(JSContext* ctx, JSValue pkg_json, const char* subpath) {
    MIKValue exports(ctx, JS_GetPropertyStr(ctx, pkg_json, "exports"));

    if (JS_IsUndefined(exports.get())) {
        /* No exports field — fall back to "main", then "./index.js" */
        MIKValue main_val(ctx, JS_GetPropertyStr(ctx, pkg_json, "main"));
        if (JS_IsString(main_val.get())) {
            return mik__dup_cstring(ctx, JS_ToCString(ctx, main_val.get()));
        }
        return js_strdup(ctx, "./index.js");
    }

    /* exports is a plain string — use it directly */
    if (JS_IsString(exports.get())) {
        return mik__dup_cstring(ctx, JS_ToCString(ctx, exports.get()));
    }

    /* exports is an object — look up the subpath */
    if (JS_IsObject(exports.get())) {
        {
            MIKValue subpath_val(ctx, JS_GetPropertyStr(ctx, exports.get(), subpath));
            if (!JS_IsUndefined(subpath_val.get()) && !JS_IsException(subpath_val.get())) {
                return mik__dup_cstring(ctx,
                                        mik__resolve_export_condition(ctx, subpath_val.get()));
            }
        }

        /* No subpath key found — when resolving ".", treat the exports object
         * itself as a conditions object. This handles the common shorthand where
         * exports is {"default": "./index.js"} instead of {".": {"default": ...}} */
        if (strcmp(subpath, ".") == 0) {
            return mik__dup_cstring(ctx, mik__resolve_export_condition(ctx, exports.get()));
        }
    }

    return NULL;
}

/*
 * Parse a bare specifier into package name (+ length) and subpath.
 * E.g. "@scope/pkg/utils" -> pkg_name="@scope/pkg", subpath="./utils"
 *      "lodash"           -> pkg_name="lodash",     subpath="."
 */
struct MIKPkgSpecifier {
    const char* pkg_name;
    int pkg_name_len;
    const char* subpath;
    char subpath_buf[PATH_MAX];
};

static bool mik__parse_pkg_specifier(const char* specifier, MIKPkgSpecifier* out) {
    out->pkg_name = specifier;

    const char* split = NULL;
    if (specifier[0] == '@') {
        const char* first_slash = strchr(specifier, '/');
        if (!first_slash) {
            return false;
        }
        split = strchr(first_slash + 1, '/');
    } else {
        split = strchr(specifier, '/');
    }

    if (split) {
        out->pkg_name_len = (int)(split - specifier);
        snprintf(out->subpath_buf, sizeof(out->subpath_buf), "./%s", split + 1);
        out->subpath = out->subpath_buf;
    } else {
        out->pkg_name_len = (int)strlen(specifier);
        out->subpath = ".";
    }
    return true;
}

/*
 * Try to resolve a package entry from a specific node_modules directory.
 * Returns a js_malloc'd absolute path on success, NULL on failure.
 */
static char* mik__try_resolve_pkg(JSContext* ctx, const char* dir, const MIKPkgSpecifier* spec) {
    char pkg_json_path[PATH_MAX];
    snprintf(pkg_json_path, sizeof(pkg_json_path), "%s/node_modules/%.*s/package.json", dir,
             spec->pkg_name_len, spec->pkg_name);

    /* Resolve logical path to filesystem path for file I/O */
    char pkg_json_fs_path[PATH_MAX];
    mik__resolve_fs_path(ctx, pkg_json_path, pkg_json_fs_path, sizeof(pkg_json_fs_path));

    JSValue pkg_json = JS_UNDEFINED;

    /* Prefer pre-compiled .bjson over source .json when available. A path
     * that does not fit is no package: the specifier was too long. */
    char bjson_fs_path[PATH_MAX];
    size_t len = strlen(pkg_json_fs_path);
    if (len < 5 || len - 5 + sizeof(".bjson") > sizeof(bjson_fs_path)) return NULL;
    memcpy(bjson_fs_path, pkg_json_fs_path, len - 5); /* strip ".json" */
    memcpy(bjson_fs_path + len - 5, ".bjson", sizeof(".bjson"));

    DynBuf dbuf;
    struct stat st;
    if (stat(bjson_fs_path, &st) == 0) {
        mik_dbuf_init(ctx, &dbuf);
        if (mik__load_file(ctx, &dbuf, bjson_fs_path) == 0) {
            pkg_json = JS_ReadObject(ctx, dbuf.buf, dbuf.size, 0);
        }
        dbuf_free(&dbuf);
    }

    /* Fall back to plain JSON */
    if (JS_IsUndefined(pkg_json)) {
        FILE* f = fopen(pkg_json_fs_path, "r");
        if (!f) {
            return NULL;
        }
        mik_dbuf_init(ctx, &dbuf);
        char buf[256];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            dbuf_put(&dbuf, (const uint8_t*)buf, n);
        }
        fclose(f);
        dbuf_putc(&dbuf, '\0');
        pkg_json = JS_ParseJSON(ctx, (const char*)dbuf.buf, dbuf.size - 1, pkg_json_path);
        dbuf_free(&dbuf);
    }

    if (JS_IsException(pkg_json)) {
        JS_FreeValue(ctx, pkg_json);
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return NULL;
    }

    char* entry = mik__resolve_pkg_entry(ctx, pkg_json, spec->subpath);
    JS_FreeValue(ctx, pkg_json);

    if (!entry) {
        return NULL;
    }

    const char* entry_path = entry;
    if (entry_path[0] == '.' && entry_path[1] == '/') {
        entry_path += 2;
    }

    char result[PATH_MAX];
    snprintf(result, sizeof(result), "%s/node_modules/%.*s/%s", dir, spec->pkg_name_len,
             spec->pkg_name, entry_path);
    js_free(ctx, entry);
    return js_strdup(ctx, result);
}

/*
 * Resolve a bare package specifier by walking up from base_dir looking for
 * node_modules/<package_name>/package.json, then resolving the entry point.
 *
 * Returns a js_malloc'd absolute path on success, NULL on failure.
 */
static char* mik__resolve_node_modules(JSContext* ctx, const char* base_dir,
                                       const char* specifier) {
    MIKPkgSpecifier spec;
    if (!mik__parse_pkg_specifier(specifier, &spec)) {
        return NULL;
    }

    char dir[PATH_MAX];
    js__pstrcpy(dir, sizeof(dir), base_dir);

    for (;;) {
        char* resolved = mik__try_resolve_pkg(ctx, dir, &spec);
        if (resolved) {
            return resolved;
        }

        char* last_sep = strrchr(dir, '/');
        if (!last_sep) {
            break;
        }
        if (last_sep == dir) {
            /* At root — try "/" once, then stop */
            if (dir[1] == '\0') {
                break;
            }
            dir[1] = '\0';
        } else {
            *last_sep = '\0';
        }
    }

    return NULL;
}

/* Anchored names (native:, mikro/, @mikrojs/) are never unloaded
 * and don't contribute meaningfully to the import graph for orphan
 * detection. We skip recording edges where the target is anchored. */
static bool mik__is_anchored_name(const char* name) {
    return strncmp(name, "native:", 7) == 0 || strncmp(name, "mikro/", 6) == 0 ||
           strncmp(name, "@mikrojs/", 9) == 0;
}

/* A name registered via MIK_REGISTER_PUBLIC_MODULE(): a package's C module,
 * imported by its bare specifier. */
static bool mik__is_public_module_name(const char* name) {
    for (mik_module_desc_t* d = mik__module_registry_head; d != nullptr; d = d->next) {
        if (strcmp(d->name, name) == 0) return true;
    }
    return false;
}

/* Whether the loader resolves `name` without the filesystem, in the order
 * mik_module_loader_inner uses: virtual modules, the module registry, then the
 * mikro/ C modules and bytecode builtins. */
static bool mik__firmware_has_module(JSContext* ctx, const char* name) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (mik_rt && mik_rt->virtual_modules.contains(name)) return true;
    if (mik__is_public_module_name(name)) return true;
    if (strncmp(name, "mikro/", 6) != 0) return false;
    /* Created at runtime startup (mik__inspect_register), so in neither table. */
    if (strcmp(name, "mikro/inspect") == 0) return true;
    const char* needs = nullptr;
    bool found = false;
    for (const auto& cm : c_modules) {
        if (strcmp(cm.name, name) == 0) {
            found = true;
            needs = cm.needs;
            break;
        }
    }
    if (!found) found = mik__find_builtin(name, &needs);
    return found && (needs == nullptr || mik__firmware_has_module(ctx, needs));
}

bool mik__module_available(JSContext* ctx, const char* name) {
    /* App code can't import native:*, and paths are app files, not firmware. */
    if (strncmp(name, "native:", 7) == 0 || name[0] == '/' || name[0] == '.') return false;
    return mik__firmware_has_module(ctx, name);
}

/* A package export whose target is C/C++ source is a native module. */
static bool mik__is_native_source(const char* path) {
    const char* ext = strrchr(path, '.');
    if (!ext) return false;
    return strcmp(ext, ".c") == 0 || strcmp(ext, ".cc") == 0 || strcmp(ext, ".cpp") == 0 ||
           strcmp(ext, ".cxx") == 0;
}

/* Record an edge in the module dependency graph: `base` imports `target`.
 * No-ops if the MIKRuntime is absent, base is empty/non-module, or target
 * is anchored. Keyed by normalized names. */
static void mik__record_import_edge(MIKRuntime* mik_rt, const char* base,
                                    const char* target) {
    if (!mik_rt || !base || !*base || !target || !*target) return;
    if (mik__is_anchored_name(target)) return;
    std::string b(base), t(target);
    mik_rt->module_imports[b].insert(t);
    mik_rt->module_importers[t].insert(b);
}

static char* mik__module_normalizer_impl(JSContext* ctx, const char* base_name,
                                         const char* name, void* opaque) {
    char *filename, *p;
    const char* r;
    int len;

    static const char internal_prefix[] = "native:";
    if (strncmp(name, internal_prefix, strlen(internal_prefix)) == 0) {
        // Only firmware-embedded modules (native:, mikro/) may import native:
        // internals.
        if (strncmp(base_name, "native:", 7) != 0 && strncmp(base_name, "mikro/", 6) != 0) {
            JS_ThrowTypeError(
                ctx, "Cannot import '%s': native modules can only be imported by firmware builtins",
                name);
            return NULL;
        }
    }

    if (name[0] != '.' && name[0] != '/') {
        /* Built-in modules pass through unchanged */
        if (strncmp(name, "mikro/", 6) == 0 || strncmp(name, "native:", 7) == 0) {
            return js_strdup(ctx, name);
        }
        /* A package's C module passes through too: the firmware provides it,
         * so it is never looked up in node_modules. */
        if (mik__is_public_module_name(name)) {
            return js_strdup(ctx, name);
        }
        /* Bare specifier — try node_modules resolution.
         * Heap-allocate the dir buffer to keep the normalizer stack frame
         * small during recursive .bjs loading. */
        {
            const char* sep = strrchr(base_name, '/');
            int dir_len = sep ? (int)(sep - base_name) : 0;
            char* base_dir = static_cast<char*>(js_malloc(ctx, dir_len + 2));
            if (base_dir) {
                if (dir_len > 0) {
                    memcpy(base_dir, base_name, dir_len);
                    base_dir[dir_len] = '\0';
                } else {
                    base_dir[0] = '.';
                    base_dir[1] = '\0';
                }
                char* resolved = mik__resolve_node_modules(ctx, base_dir, name);
                js_free(ctx, base_dir);
                if (resolved && mik__is_native_source(resolved)) {
                    /* A registered native module never reaches node_modules, so
                     * this one is not in the firmware. */
                    js_free(ctx, resolved);
                    JS_ThrowTypeError(ctx,
                                      "Cannot import '%s': this firmware was not built with that "
                                      "native module. Flash firmware that was built with it.",
                                      name);
                    return NULL;
                }
                if (resolved) {
                    return resolved;
                }
            }
        }
        /* Fall back to returning the name as-is (for built-in prefixes etc.) */
        return js_strdup(ctx, name);
    }

    /* Absolute paths are already fully qualified — don't prepend the
     * caller's directory. */
    if (name[0] == MIK__PATHSEP_POSIX) {
        /* Module names are relative to the app dir, so one that starts with it
         * is an fs path (import.meta.dirname or path), which would not load. */
        MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
        const char* app_dir = mik_rt ? mik_rt->app_dir : nullptr;
        size_t n = app_dir ? strlen(app_dir) : 0;
        if (n > 0 && strncmp(name, app_dir, n) == 0 && (name[n] == '/' || name[n] == '\0')) {
            JS_ThrowTypeError(ctx,
                              "Cannot import '%s': import.meta.dirname and import.meta.path are "
                              "file paths for mikro/fs. Import modules with a relative "
                              "specifier, such as './x.js'.",
                              name);
            return NULL;
        }
        return js_strdup(ctx, name);
    }

    const char* sep = strrchr(base_name, MIK__PATHSEP);
    if (sep) {
        len = sep - base_name;
    } else {
        len = 0;
    }
    /* A rooted base ('/main.js') has dirname '/', not "" */
    bool rooted = base_name[0] == MIK__PATHSEP_POSIX;

    filename = static_cast<char*>(js_malloc(ctx, len + strlen(name) + 1 + 1));
    if (!filename) {
        return NULL;
    }
    memcpy(filename, base_name, len);
    filename[len] = '\0';

    /* we only normalize the leading '..' or '.' */
    r = name;
    for (;;) {
        if (r[0] == '.' && r[1] == MIK__PATHSEP_POSIX) {
            r += 2;
        } else if (r[0] == '.' && r[1] == '.' && r[2] == MIK__PATHSEP_POSIX) {
            /* remove the last path element of filename, except if "."
               or ".." */
            if (filename[0] == '\0') {
                if (!rooted) {
                    break;
                }
                /* the parent of the root is the root */
                r += 3;
                continue;
            }
            p = strrchr(filename, MIK__PATHSEP);
            if (!p) {
                p = filename;
            } else {
                p++;
            }
            if (!strcmp(p, ".") || !strcmp(p, "..")) {
                break;
            }
            if (p > filename) {
                p--;
            }
            *p = '\0';
            r += 3;
        } else {
            break;
        }
    }
    if (filename[0] != '\0' || rooted) {
        strcat(filename, MIK__PATHSEP_STR);
    }
    strcat(filename, r);

    return filename;
}

#undef MIK__PATHSEP
#undef MIK__PATHSEP_STR
#undef MIK__PATHSEP_POSIX

char* mik_module_normalizer(JSContext* ctx, const char* base_name, const char* name,
                            void* opaque) {
    char* normalized = mik__module_normalizer_impl(ctx, base_name, name, opaque);
    if (normalized) {
        mik__record_import_edge(MIK_GetRuntime(ctx), base_name, normalized);
    }
    return normalized;
}

/* ─── Module unload ─────────────────────────────────────────────────── */

/* Mirror of QuickJS's JSModuleStatus enum. The header can't expose the
 * constants (would clash with the internal enum when quickjs.c compiles),
 * so we re-declare the one status value we care about. */
#define MIK__MODULE_STATUS_EVALUATED 5

/* The loaded module with this name, if it has finished evaluating. */
static JSModuleDef* mik__find_evaluated_module(JSContext* ctx, const char* name) {
    JSAtom atom = JS_NewAtom(ctx, name);
    JSModuleDef* m = JS_FindLoadedModule(ctx, atom);
    JS_FreeAtom(ctx, atom);
    return m && JS_GetModuleStatus(ctx, m) == MIK__MODULE_STATUS_EVALUATED ? m : nullptr;
}

/* True if a module outside `scheduled` statically imports `m`. Unlike
 * module_importers, this leaves out dynamic imports. */
static bool mik__has_live_importer(JSContext* ctx, JSModuleDef* m,
                                   const std::unordered_set<std::string>& scheduled) {
    for (int i = 0; JSModuleDef* importer = JS_GetModuleImporter(ctx, m, i); i++) {
        JSAtom atom = JS_GetModuleName(ctx, importer);
        const char* name = JS_AtomToCString(ctx, atom);
        JS_FreeAtom(ctx, atom);
        if (!name) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return true;
        }
        bool live = scheduled.count(name) == 0;
        JS_FreeCString(ctx, name);
        if (live) return true;
    }
    return false;
}

int mik__unload_module(JSContext* ctx, const char* normalized_name) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    if (!mik_rt) {
        JS_ThrowInternalError(ctx, "mik__unload_module requires a MIKRuntime");
        return -1;
    }
    if (mik__is_anchored_name(normalized_name)) {
        JS_ThrowTypeError(ctx, "cannot unload builtin module '%s'", normalized_name);
        return -1;
    }

    /* Verify the root module is loaded before we start unwinding. */
    JSAtom root_atom = JS_NewAtom(ctx, normalized_name);
    JSModuleDef* root_m = JS_FindLoadedModule(ctx, root_atom);
    JS_FreeAtom(ctx, root_atom);
    if (!root_m) {
        JS_ThrowTypeError(ctx, "module '%s' is not loaded", normalized_name);
        return -1;
    }
    int root_status = JS_GetModuleStatus(ctx, root_m);
    if (root_status != MIK__MODULE_STATUS_EVALUATED) {
        JS_ThrowTypeError(ctx,
                          "cannot unload '%s': module is not evaluated (status=%d)",
                          normalized_name, root_status);
        return -1;
    }

    /* BFS through the import graph, collecting modules to unload.
     * A dep is scheduled only if every one of its importers is itself
     * being unloaded in this pass (i.e. it becomes an orphan). One that is
     * still evaluating stays, and so do its own deps. */
    std::unordered_set<std::string> scheduled;
    std::vector<std::string> order;
    scheduled.insert(normalized_name);
    order.emplace_back(normalized_name);

    for (size_t i = 0; i < order.size(); i++) {
        const std::string& cur = order[i];
        auto imports_it = mik_rt->module_imports.find(cur);
        if (imports_it == mik_rt->module_imports.end()) continue;
        for (const std::string& dep : imports_it->second) {
            if (scheduled.count(dep)) continue;
            if (mik__is_anchored_name(dep.c_str())) continue;

            auto importers_it = mik_rt->module_importers.find(dep);
            if (importers_it == mik_rt->module_importers.end()) continue;

            bool becomes_orphan = true;
            for (const std::string& importer : importers_it->second) {
                if (scheduled.count(importer) == 0) {
                    becomes_orphan = false;
                    break;
                }
            }
            if (becomes_orphan && mik__find_evaluated_module(ctx, dep.c_str())) {
                scheduled.insert(dep);
                order.emplace_back(dep);
            }
        }
    }

    /* A live module still imports the root: keep the whole tree. */
    if (mik__has_live_importer(ctx, root_m, scheduled)) return 0;

    int freed_count = 0;
    for (const std::string& name : order) {
        JSModuleDef* m = mik__find_evaluated_module(ctx, name.c_str());
        if (!m) continue;
        JS_FreeModule(ctx, m);
        freed_count++;
    }

    /* Scrub the graph: drop unloaded nodes as importers of anything they
     * imported, and remove their own import/importer entries. */
    for (const std::string& name : order) {
        auto imports_it = mik_rt->module_imports.find(name);
        if (imports_it != mik_rt->module_imports.end()) {
            for (const std::string& dep : imports_it->second) {
                auto imp_it = mik_rt->module_importers.find(dep);
                if (imp_it != mik_rt->module_importers.end()) {
                    imp_it->second.erase(name);
                    if (imp_it->second.empty()) mik_rt->module_importers.erase(imp_it);
                }
            }
            mik_rt->module_imports.erase(imports_it);
        }
        mik_rt->module_importers.erase(name);
    }

    return freed_count;
}

/* Resolve `ns` to the loaded module it is the namespace of, returning its
 * normalized name as a C string (caller frees via JS_FreeCString), or NULL
 * if `ns` is not an object or not a loaded module's namespace. */
static const char* mik__module_name_from_ns(JSContext* ctx, JSValueConst ns) {
    if (!JS_IsObject(ns)) return nullptr;
    JSModuleDef* m = JS_FindModuleByNamespace(ctx, ns);
    if (!m) return nullptr;
    JSAtom atom = JS_GetModuleName(ctx, m);
    const char* name = JS_AtomToCString(ctx, atom);
    JS_FreeAtom(ctx, atom);
    return name;
}

int mik__unload_namespace(JSContext* ctx, JSValueConst ns) {
    const char* name = mik__module_name_from_ns(ctx, ns);
    if (!name) return 0; /* not a loaded module's namespace: idempotent no-op */
    int rv = mik__unload_module(ctx, name);
    JS_FreeCString(ctx, name);
    return rv;
}

bool mik__is_unloadable_namespace(JSContext* ctx, JSValueConst ns) {
    const char* name = mik__module_name_from_ns(ctx, ns);
    if (!name) return false;
    bool ok = !mik__is_anchored_name(name);
    JS_FreeCString(ctx, name);
    return ok;
}

/* Load `specifier` through the module loader on behalf of `importer` and
 * return its namespace. Goes through the loader (not the C-module table
 * directly) so virtual-module overrides keep documented precedence.
 *
 * A PENDING evaluation promise is normal even for fully synchronous modules:
 * quickjs-ng settles it through the job queue when this runs inside an outer
 * module graph. Two invariants, picked by `require_evaluated`:
 *  - false: the caller only stores the namespace or reads hoisted function
 *    exports, which are safe from instantiation onward.
 *  - true: the caller immediately reads or invokes const/class exports, so
 *    the module body must have finished running (status EVALUATED); a module
 *    parked in top-level await fails with a clear error instead of TDZ. */
JSValue mik__load_module_ns(JSContext* ctx, const char* importer, const char* specifier,
                            bool require_evaluated) {
    JSAtom name = JS_NewAtom(ctx, specifier);
    JSModuleDef* m = JS_FindLoadedModule(ctx, name);
    if (!m) {
        MIKValue p(ctx, JS_LoadModule(ctx, importer, specifier, JS_UNDEFINED));
        if (JS_IsException(p.get())) {
            /* Propagate the loader's real error (e.g. a syntax error in a
             * virtual stub), not a generic resolution failure. */
            JS_FreeAtom(ctx, name);
            return JS_EXCEPTION;
        }
        if (JS_PromiseState(ctx, p.get()) == JS_PROMISE_REJECTED) {
            JSValue reason = JS_PromiseResult(ctx, p.get());
            JS_PromiseMarkAsHandled(ctx, p.get());
            JS_FreeAtom(ctx, name);
            return JS_Throw(ctx, reason);
        }
        /* A PENDING promise (top-level-await stub) may still reject later;
         * mark it handled so that surfaces as a load error, not as an
         * unhandled-rejection report. Harmless for the fulfilled case. */
        JS_PromiseMarkAsHandled(ctx, p.get());
        m = JS_FindLoadedModule(ctx, name);
    }
    JS_FreeAtom(ctx, name);
    if (!m) {
        return JS_ThrowTypeError(ctx, "Failed to resolve module specifier '%s'", specifier);
    }
    /* 5 == EVALUATED; quickjs.h documents the numbering but exports no enum. */
    if (require_evaluated && JS_GetModuleStatus(ctx, m) != 5) {
        return JS_ThrowReferenceError(
            ctx, "Module '%s' has not finished evaluating (top-level await is not supported here)",
            specifier);
    }
    return JS_GetModuleNamespace(ctx, m);
}
