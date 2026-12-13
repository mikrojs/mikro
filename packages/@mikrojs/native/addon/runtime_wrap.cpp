#include "runtime_wrap.h"

#include <quickjs.h>

#include <charconv>
#include <string_view>

#include "mikrojs/private.h"
#include "mikrojs/utils.h"
#include "mikrojs/value.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

/* Declared in platform_node.cpp */
extern "C" const MIKPlatform* MIK_NodePlatform(void);

/* Dynamic module data slot for the host bridge, set during RuntimeWrap construction */
static int s_host_slot = -1;

/* A property of a thrown value, or undefined: primitives are not read, and a
 * throwing getter is drained so the original exception gets reported. */
static JSValue mik__exc_prop(JSContext* ctx, JSValueConst exc, const char* name) {
    if (!JS_IsObject(exc)) return JS_UNDEFINED;
    JSValue v = JS_GetPropertyStr(ctx, exc, name);
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return JS_UNDEFINED;
    }
    return v;
}

/* String(exc), draining a failed conversion (a thrown Symbol). */
static const char* mik__exc_cstring(JSContext* ctx, JSValueConst exc) {
    const char* s = JS_ToCString(ctx, exc);
    if (!s) JS_FreeValue(ctx, JS_GetException(ctx));
    return s;
}

/* ── native:mikro/host C module ──────────────────────────────────────────── */

static JSValue mik__host_send(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    auto* bridge = static_cast<HostBridge*>(MIK_GetModuleData(mik_rt, s_host_slot));
    if (!bridge) {
        return JS_ThrowInternalError(ctx, "native:mikro/host bridge not initialized");
    }

    const char* type = JS_ToCString(ctx, argv[0]);
    if (!type) return JS_EXCEPTION;
    const char* data = argc > 1 ? JS_ToCString(ctx, argv[1]) : nullptr;

    bridge->outbound_messages.emplace_back(type, data ? data : "");

    JS_FreeCString(ctx, type);
    if (data) JS_FreeCString(ctx, data);
    return JS_UNDEFINED;
}

static JSValue mik__host_on_message(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    auto* bridge = static_cast<HostBridge*>(MIK_GetModuleData(mik_rt, s_host_slot));
    if (!bridge) {
        return JS_ThrowInternalError(ctx, "native:mikro/host bridge not initialized");
    }

    if (!JS_IsFunction(ctx, argv[0])) {
        return JS_ThrowTypeError(ctx, "onMessage expects a function");
    }

    if (!JS_IsUndefined(bridge->on_message_callback)) {
        JS_FreeValue(ctx, bridge->on_message_callback);
    }
    bridge->on_message_callback = JS_DupValue(ctx, argv[0]);
    return JS_UNDEFINED;
}

/* Bridges the Node promise an RPC handler returned to a QuickJS promise. The
 * resolve/reject functions go into the bridge's table now, so freeing the
 * runtime frees them; the Node callbacks carry only the id and post a message,
 * and check `alive` because they can run after the bridge is deleted. */
static JSValue mik__host_bridge_promise(JSContext* ctx, Napi::Env env, HostBridge* bridge,
                                        Napi::Object promise) {
    static uint32_t rpc_id_counter = 0;
    uint32_t rpc_id = rpc_id_counter++;
    std::shared_ptr<bool> alive = bridge->alive;

    Napi::Function on_fulfilled =
        Napi::Function::New(env, [alive, bridge, rpc_id](const Napi::CallbackInfo& info) {
            if (!*alive) return;
            std::string result_json = "null";
            if (info.Length() > 0 && info[0].IsString()) {
                result_json = info[0].As<Napi::String>().Utf8Value();
            }
            bridge->inbound_messages.emplace_back("__rpc:resolve:" + std::to_string(rpc_id),
                                                  result_json);
        });
    Napi::Function on_rejected =
        Napi::Function::New(env, [alive, bridge, rpc_id](const Napi::CallbackInfo& info) {
            if (!*alive) return;
            std::string err_msg = "RPC error";
            if (info.Length() > 0 && info[0].IsString()) {
                err_msg = info[0].As<Napi::String>().Utf8Value();
            } else if (info.Length() > 0 && info[0].IsObject()) {
                Napi::Value message = info[0].As<Napi::Object>().Get("message");
                if (message.IsString()) err_msg = message.As<Napi::String>().Utf8Value();
            }
            bridge->inbound_messages.emplace_back("__rpc:reject:" + std::to_string(rpc_id),
                                                  err_msg);
        });
    /* Then callbacks never run synchronously, so the table entry below is in
     * place before either one posts. */
    Napi::Value then = promise.Get("then");
    if (!then.IsFunction()) return JS_ThrowTypeError(ctx, "RPC handler returned a bad Promise");
    then.As<Napi::Function>().Call(promise, {on_fulfilled, on_rejected});

    JSValue resolving_funcs[2];
    JSValue qjs_promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(qjs_promise)) return JS_EXCEPTION;
    bridge->pending_rpc[rpc_id] = {resolving_funcs[0], resolving_funcs[1]};
    return qjs_promise;
}

static JSValue mik__host_call(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    auto* bridge = static_cast<HostBridge*>(MIK_GetModuleData(mik_rt, s_host_slot));
    if (!bridge) {
        return JS_ThrowInternalError(ctx, "native:mikro/host bridge not initialized");
    }
    if (bridge->rpc_handler.IsEmpty() || !bridge->current_env) {
        return JS_ThrowInternalError(ctx, "native:mikro/host RPC handler not set");
    }

    const char* method_c = JS_ToCString(ctx, argv[0]);
    if (!method_c) return JS_EXCEPTION;
    std::string method = method_c;
    JS_FreeCString(ctx, method_c);
    std::string args_json = "[]";
    if (argc > 1) {
        const char* args_c = JS_ToCString(ctx, argv[1]);
        if (!args_c) return JS_EXCEPTION;
        args_json = args_c;
        JS_FreeCString(ctx, args_c);
    }

    Napi::Env env(bridge->current_env);
    Napi::HandleScope scope(env);

    /* A C++ exception must not unwind through the QuickJS frames above us,
     * so everything that can throw a Napi::Error stays inside the try. */
    try {
        Napi::Value result = bridge->rpc_handler.Call(
            {Napi::String::New(env, method), Napi::String::New(env, args_json)});
        if (result.IsPromise()) {
            return mik__host_bridge_promise(ctx, env, bridge, result.As<Napi::Object>());
        }
        if (result.IsUndefined() || result.IsNull()) return JS_UNDEFINED;
        if (!result.IsString()) {
            return JS_ThrowTypeError(ctx,
                                     "RPC handler must return a string, a Promise or undefined");
        }
        return JS_NewString(ctx, result.As<Napi::String>().Utf8Value().c_str());
    } catch (const Napi::Error& e) {
        return mik__throw_panic(ctx, "RPC handler error: %s", e.Message().c_str());
    }
}

static const JSCFunctionListEntry mik__host_funcs[] = {
    JS_CFUNC_DEF("send", 2, mik__host_send),
    JS_CFUNC_DEF("onMessage", 1, mik__host_on_message),
    JS_CFUNC_DEF("call", 2, mik__host_call),
};

static int mik__host_module_init(JSContext* ctx, JSModuleDef* m) {
    return JS_SetModuleExportList(ctx, m, mik__host_funcs, countof(mik__host_funcs));
}

/* Loop consumer: delivers inbound messages to the JS onMessage callback */
static void mik__host_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    auto* bridge = static_cast<HostBridge*>(MIK_GetModuleData(mik_rt, s_host_slot));
    if (!bridge) return;
    if (bridge->inbound_messages.empty()) return;

    /* Move messages out so the callback can safely post new messages */
    auto messages = std::move(bridge->inbound_messages);
    bridge->inbound_messages.clear();

    for (const auto& [type, data] : messages) {
        /* Handle async RPC resolve/reject messages */
        if (type.starts_with("__rpc:resolve:") || type.starts_with("__rpc:reject:")) {
            bool is_resolve = type.starts_with("__rpc:resolve:");
            /* postMessage() can forge these types: a bad id is ignored, and
             * std::stoul would throw through MIK_Loop. */
            std::string_view id_text = std::string_view(type).substr(is_resolve ? 14 : 13);
            uint32_t rpc_id = 0;
            auto [end, ec] =
                std::from_chars(id_text.data(), id_text.data() + id_text.size(), rpc_id);
            if (ec != std::errc() || end != id_text.data() + id_text.size()) continue;
            auto it = bridge->pending_rpc.find(rpc_id);
            if (it != bridge->pending_rpc.end()) {
                JSValue func = is_resolve ? it->second.resolve : it->second.reject;
                JSValue other = is_resolve ? it->second.reject : it->second.resolve;
                JSValue arg;
                if (is_resolve) {
                    arg = data.empty() ? JS_UNDEFINED : JS_NewString(ctx, data.c_str());
                } else {
                    arg = JS_NewError(ctx);
                    if (!JS_IsException(arg)) {
                        JS_DefinePropertyValueStr(ctx, arg, "message",
                                                  JS_NewString(ctx, data.c_str()),
                                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
                    }
                }
                if (JS_IsException(arg)) { /* out of memory: report it, settle anyway */
                    mik_dump_error(ctx);
                    arg = JS_UNDEFINED;
                }
                MIKValue ret(ctx, JS_Call(ctx, func, JS_UNDEFINED, 1, &arg));
                JS_FreeValue(ctx, arg);
                JS_FreeValue(ctx, func);
                JS_FreeValue(ctx, other);
                bridge->pending_rpc.erase(it);
            }
            continue;
        }

        /* Regular messages — deliver to onMessage callback if set */
        if (!JS_IsUndefined(bridge->on_message_callback)) {
            JSValue args[2] = {
                JS_NewString(ctx, type.c_str()),
                JS_NewString(ctx, data.c_str()),
            };
            MIKValue ret(ctx, JS_Call(ctx, bridge->on_message_callback, JS_UNDEFINED, 2, args));
            JS_FreeValue(ctx, args[0]);
            JS_FreeValue(ctx, args[1]);
            if (JS_IsException(ret.get())) {
                mik_dump_error(ctx);
            }
        }
    }
}

static void mik__host_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    auto* bridge = static_cast<HostBridge*>(MIK_GetModuleData(mik_rt, s_host_slot));
    if (!bridge) return;
    if (!JS_IsUndefined(bridge->on_message_callback)) {
        JS_FreeValue(ctx, bridge->on_message_callback);
        bridge->on_message_callback = JS_UNDEFINED;
    }
    /* Free any pending RPC resolve/reject functions */
    for (auto& [id, rpc] : bridge->pending_rpc) {
        JS_FreeValue(ctx, rpc.resolve);
        JS_FreeValue(ctx, rpc.reject);
    }
    bridge->pending_rpc.clear();
    /* Bridge memory is owned by RuntimeWrap, freed in destructor */
}

/* ── RuntimeWrap ─────────────────────────────────────────────────── */

Napi::Object RuntimeWrap::Init(Napi::Env env, Napi::Object exports) {
    Napi::Function func = DefineClass(env, "MikroRuntime",
                                      {
                                          InstanceMethod("evalModule", &RuntimeWrap::EvalModule),
                                          InstanceMethod("evalModuleContent", &RuntimeWrap::EvalModuleContent),
                                          InstanceMethod("evalScript", &RuntimeWrap::EvalScript),
                                          InstanceMethod("evalForRepl", &RuntimeWrap::EvalForRepl),
                                          InstanceMethod("loopOnce", &RuntimeWrap::LoopOnce),
                                          InstanceMethod("nextWakeUs", &RuntimeWrap::NextWakeUs),
                                          InstanceMethod("dispose", &RuntimeWrap::Dispose),
                                          InstanceMethod("registerModuleSource", &RuntimeWrap::RegisterModuleSource),
                                          InstanceMethod("drainMessages", &RuntimeWrap::DrainMessages),
                                          InstanceMethod("postMessage", &RuntimeWrap::PostMessage),
                                          InstanceMethod("setPreprocessor", &RuntimeWrap::SetPreprocessor),
                                          InstanceMethod("setRpcHandler", &RuntimeWrap::SetRpcHandler),
                                          InstanceMethod("enableProfiling", &RuntimeWrap::EnableProfiling),
                                          InstanceMethod("getProfile", &RuntimeWrap::GetProfile),
                                          InstanceMethod("getProfileBaseline", &RuntimeWrap::GetProfileBaseline),
                                          InstanceMethod("memoryUsage", &RuntimeWrap::MemoryUsage),
                                          InstanceMethod("gc", &RuntimeWrap::Gc),
                                          InstanceMethod("enableTestHelpers",
                                                         &RuntimeWrap::EnableTestHelpers),
                                      });

    Napi::FunctionReference* constructor = new Napi::FunctionReference();
    *constructor = Napi::Persistent(func);
    env.SetInstanceData(constructor);

    exports.Set("MikroRuntime", func);
    return exports;
}

RuntimeWrap::RuntimeWrap(const Napi::CallbackInfo& info) : Napi::ObjectWrap<RuntimeWrap>(info) {
    Napi::Env env = info.Env();

    /* Set the Node.js platform before creating the runtime */
    MIK_SetPlatform(MIK_NodePlatform());

    MIKRunOptions options;
    MIK_DefaultOptions(&options);

    Napi::Object opts;
    if (info.Length() > 0 && info[0].IsObject()) {
        opts = info[0].As<Napi::Object>();
        if (opts.Has("memLimit")) {
            options.mem_limit = opts.Get("memLimit").As<Napi::Number>().Int32Value();
        }
        if (opts.Has("stackSize")) {
            options.stack_size = opts.Get("stackSize").As<Napi::Number>().Uint32Value();
        }
    }

    mik_rt_ = MIK_NewRuntimeOptions(&options);
    if (!mik_rt_) {
        Napi::Error::New(env, "Failed to create MikroJS runtime").ThrowAsJavaScriptException();
        return;
    }

    /* Register native:mikro/host C module + host bridge */
    host_bridge_ = new HostBridge();
    /* One slot for the host bridge, shared by every Runtime in this process.
     * Reserving per instance would consume the table after a handful. */
    if (s_host_slot < 0) s_host_slot = MIK_ReserveModuleSlot();
    host_slot_ = s_host_slot;
    MIK_SetModuleData(mik_rt_, host_slot_, host_bridge_);

    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    JSModuleDef* host_mod = JS_NewCModule(ctx, "native:mikro/host", mik__host_module_init);
    if (host_mod) {
        JS_AddModuleExportList(ctx, host_mod, mik__host_funcs, countof(mik__host_funcs));
    }

    MIK_RegisterLoopConsumer(mik_rt_, mik__host_consume, mik__host_destroy);
    MIK_SetErrorHandler(mik_rt_, ErrorHandlerCallback, this);
    MIK_SetOOMHandler(mik_rt_, OOMHandlerCallback, this);
    /* Route __testEmit through the host bridge as a `test` host message
     * when test helpers are enabled. Setting the handler is cheap (two
     * pointer assignments) and harmless if the helpers are never installed
     * — mik__test_emit only invokes it when the C-level globals exist and
     * something calls __testEmit. */
    MIK_SetTestEmitHandler(mik_rt_, TestEmitHandlerCallback, this);

    /* Apply one-time options that must be set before evalModule */
    if (!opts.IsEmpty()) {
        if (opts.Has("fsBasePath") && opts.Get("fsBasePath").IsString()) {
            fs_base_path_ = opts.Get("fsBasePath").As<Napi::String>().Utf8Value();
            MIK_SetFSBasePath(mik_rt_, fs_base_path_.c_str());
        }

        if (opts.Has("appDir") && opts.Get("appDir").IsString()) {
            app_dir_ = opts.Get("appDir").As<Napi::String>().Utf8Value();
            MIK_SetAppDir(mik_rt_, app_dir_.c_str());
        }

        if (opts.Has("fsRoot") && opts.Get("fsRoot").IsString()) {
            fs_root_ = opts.Get("fsRoot").As<Napi::String>().Utf8Value();
            MIK_SetFSRoot(mik_rt_, fs_root_.c_str());
        }

        if (opts.Has("fsLimit") && opts.Get("fsLimit").IsNumber()) {
            MIK_SetFSLimit(mik_rt_, opts.Get("fsLimit").As<Napi::Number>().Uint32Value());
        }

        if (opts.Has("fsReadMax") && opts.Get("fsReadMax").IsNumber()) {
            MIK_SetFSReadMax(mik_rt_, opts.Get("fsReadMax").As<Napi::Number>().Uint32Value());
        }

        if (opts.Has("env") && opts.Get("env").IsObject()) {
            Napi::Object env_obj = opts.Get("env").As<Napi::Object>();
            Napi::Array keys = env_obj.GetPropertyNames();
            for (uint32_t i = 0; i < keys.Length(); i++) {
                Napi::Value key = keys[i];
                Napi::Value val = env_obj.Get(key);
                if (key.IsString() && val.IsString()) {
                    MIK_SetEnvVar(mik_rt_, key.As<Napi::String>().Utf8Value().c_str(),
                                  val.As<Napi::String>().Utf8Value().c_str());
                }
            }
            MIK_RebuildEnv(mik_rt_);
        }

        if (opts.Has("modules") && opts.Get("modules").IsObject()) {
            Napi::Object mods = opts.Get("modules").As<Napi::Object>();
            Napi::Array keys = mods.GetPropertyNames();
            for (uint32_t i = 0; i < keys.Length(); i++) {
                Napi::Value key = keys[i];
                Napi::Value val = mods.Get(key);
                if (key.IsString() && val.IsString()) {
                    std::string name = key.As<Napi::String>().Utf8Value();
                    std::string source = val.As<Napi::String>().Utf8Value();
                    MIK_RegisterVirtualModule(mik_rt_, name.c_str(), source.c_str(), source.size());
                }
            }
        }
    }
}

RuntimeWrap::~RuntimeWrap() {
    if (mik_rt_) {
        MIK_FreeRuntime(mik_rt_);
        mik_rt_ = nullptr;
    }
    delete host_bridge_;
    host_bridge_ = nullptr;
}

Napi::Value RuntimeWrap::EvalModule(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    current_env_ = env;
    if (host_bridge_) host_bridge_->current_env = env;

    if (info.Length() < 1 || !info[0].IsString()) {
        Napi::TypeError::New(env, "filename must be a string").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string filename = info[0].As<Napi::String>().Utf8Value();
    bool is_main = true;
    if (info.Length() > 1 && info[1].IsBoolean()) {
        is_main = info[1].As<Napi::Boolean>().Value();
    }

    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    MIKValue result(ctx, MIK_EvalModule(ctx, filename.c_str(), is_main));

    if (JS_IsException(result.get())) {
        MIKValue exc(ctx, JS_GetException(ctx));

        /* Build a descriptive error message with name, message, and stack. */
        std::string err_msg;
        MIKValue name_val(ctx, mik__exc_prop(ctx, exc.get(), "name"));
        MIKValue msg_val(ctx, mik__exc_prop(ctx, exc.get(), "message"));
        MIKValue stack_val(ctx, mik__exc_prop(ctx, exc.get(), "stack"));

        const char* name =
            JS_IsString(name_val.get()) ? JS_ToCString(ctx, name_val.get()) : nullptr;
        const char* msg = JS_IsString(msg_val.get()) ? JS_ToCString(ctx, msg_val.get()) : nullptr;
        const char* stack =
            JS_IsString(stack_val.get()) ? JS_ToCString(ctx, stack_val.get()) : nullptr;

        if (name && name[0]) {
            err_msg = name;
            if (msg && msg[0]) {
                err_msg += ": ";
                err_msg += msg;
            }
        } else if (msg && msg[0]) {
            err_msg = msg;
        } else {
            /* Not an Error object — the module threw a primitive. The most
             * common cause of a null/undefined exception here is *recursive*
             * OOM: QuickJS ran out of budget, called JS_ThrowOutOfMemory,
             * which tried to allocate an InternalError to throw, which
             * itself failed because the runtime is still out of memory. The
             * JS_ThrowOutOfMemory re-entrance guard makes the second call a
             * no-op, so the exception slot keeps whatever it had (often
             * null). A *clean* OOM produces a proper InternalError with
             * message "out of memory" and is handled by the name+message
             * branch above.
             *
             * Detection: if QuickJS's remaining budget is too small to
             * allocate even a trivial object (< ~2 KB, the typical size of
             * an Error + its message atom + stack trace), and we see a
             * primitive exception, it's recursive OOM. This is
             * deterministic regardless of total heap size — it compares
             * absolute headroom, not a percentage. */
            static const long OOM_HEADROOM_THRESHOLD = 2048;
            JSMemoryUsage mem;
            JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mem);
            long headroom =
                mem.malloc_limit > 0 ? (long)mem.malloc_limit - (long)mem.malloc_size : LONG_MAX;
            bool likely_oom = headroom < OOM_HEADROOM_THRESHOLD;

            if (likely_oom) {
                char stats[96];
                snprintf(stats, sizeof(stats), "%ld / %ld bytes used, %ld bytes free",
                         (long)mem.malloc_size, (long)mem.malloc_limit, headroom);
                err_msg = "Likely out of memory while loading '";
                err_msg += filename;
                err_msg += "' (QuickJS heap: ";
                err_msg += stats;
                err_msg += "). Budget exhausted before an error object could be allocated. ";
                err_msg += "Increase the runtime memory limit (lower `memReserved` in ";
                err_msg += "mikro.config.ts, or raise sim mem-limit) or split the module ";
                err_msg += "graph with dynamic imports.";

                /* Also signal the host so non-addon consumers (host bridge,
                 * telemetry, watchdogs) get notified through the common
                 * MIK_ReportOOM path. Safe to call with JS heap exhausted —
                 * operates on C state only. */
                MIKOOMEvent event = {};
                event.phase = MIK_OOM_POST_EVAL_DETECTED;
                event.filename = filename.c_str();
                event.malloc_size = (size_t)mem.malloc_size;
                event.malloc_limit = (size_t)mem.malloc_limit;
                event.headroom = headroom > 0 ? (size_t)headroom : 0;
                MIK_ReportOOM(mik_rt_, &event);
            } else {
                const char* str = mik__exc_cstring(ctx, exc.get());
                err_msg = "Module evaluation threw a non-Error value (";
                err_msg += str ? str : "?";
                err_msg += ") while loading '";
                err_msg += filename;
                err_msg += "'. Check top-level code in the module graph for ";
                err_msg += "`throw null`, `Promise.reject(null)`, or an unhandled ";
                err_msg += "rejection during initialization.";
                if (str) JS_FreeCString(ctx, str);
            }
        }

        if (stack && stack[0]) {
            err_msg += "\n";
            err_msg += stack;
        }

        if (name) JS_FreeCString(ctx, name);
        if (msg) JS_FreeCString(ctx, msg);
        if (stack) JS_FreeCString(ctx, stack);

        Napi::Error::New(env, err_msg).ThrowAsJavaScriptException();
        return env.Undefined();
    }

    return env.Undefined();
}

Napi::Value RuntimeWrap::EvalModuleContent(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    current_env_ = env;
    if (host_bridge_) host_bridge_->current_env = env;

    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        Napi::TypeError::New(env, "filename and content must be strings")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string filename = info[0].As<Napi::String>().Utf8Value();
    std::string content = info[1].As<Napi::String>().Utf8Value();

    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    MIKValue result(ctx, MIK_EvalModuleContent(ctx, filename.c_str(), content.c_str(),
                                               content.size()));

    if (JS_IsException(result.get())) {
        MIKValue exc(ctx, JS_GetException(ctx));
        std::string err_msg;

        MIKValue name_val(ctx, mik__exc_prop(ctx, exc.get(), "name"));
        MIKValue msg_val(ctx, mik__exc_prop(ctx, exc.get(), "message"));
        MIKValue stack_val(ctx, mik__exc_prop(ctx, exc.get(), "stack"));

        const char* name =
            JS_IsString(name_val.get()) ? JS_ToCString(ctx, name_val.get()) : nullptr;
        const char* msg = JS_IsString(msg_val.get()) ? JS_ToCString(ctx, msg_val.get()) : nullptr;
        const char* stack =
            JS_IsString(stack_val.get()) ? JS_ToCString(ctx, stack_val.get()) : nullptr;

        if (name && name[0]) {
            err_msg = name;
            if (msg && msg[0]) {
                err_msg += ": ";
                err_msg += msg;
            }
        } else if (msg && msg[0]) {
            err_msg = msg;
        } else {
            const char* str = mik__exc_cstring(ctx, exc.get());
            err_msg = str ? str : "EvalModuleContent failed";
            if (str) JS_FreeCString(ctx, str);
        }

        if (stack && stack[0]) {
            err_msg += "\n";
            err_msg += stack;
        }

        if (name) JS_FreeCString(ctx, name);
        if (msg) JS_FreeCString(ctx, msg);
        if (stack) JS_FreeCString(ctx, stack);

        Napi::Error::New(env, err_msg).ThrowAsJavaScriptException();
        return env.Undefined();
    }

    return env.Undefined();
}

Napi::Value RuntimeWrap::EvalScript(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    current_env_ = env;
    if (host_bridge_) host_bridge_->current_env = env;

    if (info.Length() < 1 || !info[0].IsString()) {
        Napi::TypeError::New(env, "code must be a string").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string code = info[0].As<Napi::String>().Utf8Value();
    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    MIKValue result(ctx, MIK_EvalScriptContent(ctx, code.c_str(), code.size()));

    if (JS_IsException(result.get())) {
        MIKValue exc(ctx, JS_GetException(ctx));
        std::string err_msg;

        MIKValue stack_val(ctx, mik__exc_prop(ctx, exc.get(), "stack"));
        MIKValue msg_val(ctx, mik__exc_prop(ctx, exc.get(), "message"));
        const char* stack =
            JS_IsString(stack_val.get()) ? JS_ToCString(ctx, stack_val.get()) : nullptr;
        const char* msg = JS_IsString(msg_val.get()) ? JS_ToCString(ctx, msg_val.get()) : nullptr;

        if (stack && stack[0]) {
            err_msg = stack;
        } else if (msg && msg[0]) {
            err_msg = msg;
        } else {
            const char* str = mik__exc_cstring(ctx, exc.get());
            err_msg = str ? str : "EvalScript failed";
            if (str) JS_FreeCString(ctx, str);
        }

        if (msg) JS_FreeCString(ctx, msg);
        if (stack) JS_FreeCString(ctx, stack);

        Napi::Error::New(env, err_msg).ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // Convert result to string for the REPL
    if (JS_IsUndefined(result.get()) || JS_IsNull(result.get())) {
        return env.Undefined();
    }

    const char* str = JS_ToCString(ctx, result.get());
    if (!str) {
        return env.Undefined();
    }
    Napi::String ret = Napi::String::New(env, str);
    JS_FreeCString(ctx, str);
    return ret;
}

Napi::Value RuntimeWrap::EvalForRepl(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    current_env_ = env;
    if (host_bridge_) host_bridge_->current_env = env;

    if (info.Length() < 1 || !info[0].IsString()) {
        Napi::TypeError::New(env, "code must be a string").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::string code = info[0].As<Napi::String>().Utf8Value();
    int depth = 2;
    if (info.Length() >= 2 && info[1].IsNumber()) {
        depth = info[1].As<Napi::Number>().Int32Value();
    }

    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    /* JS_EVAL_FLAG_ASYNC enables top-level await — the user can type
     * `await Promise.resolve(42)` or `await "foo"` at the REPL. The result
     * is a Promise we pump until it settles. JS_EVAL_FLAG_BACKTRACE_BARRIER
     * keeps the user's stack from leaking into eval-induced exceptions. */
    JSValue result = JS_Eval(ctx, code.c_str(), code.size(), "<eval>",
                             JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_ASYNC |
                                 JS_EVAL_FLAG_BACKTRACE_BARRIER);

    /* If async eval, drain microtasks until the wrapper Promise settles.
     * `mik__execute_jobs` runs all queued microtasks per call; the iteration
     * cap is a safety net against a script that builds an infinite chain
     * without hitting a real await. Real timer-driven awaits won't settle
     * here (timers run on the outer loop) — for those the eval will appear
     * to hang then time out, matching device REPL semantics. */
    if (!JS_IsException(result) && JS_IsPromise(result)) {
        /* A rejection is reported by the throw below. Mark the wrapper handled
         * now: mik__execute_jobs flushes unhandled rejections, and would
         * otherwise report it and stop the app before this loop sees it. */
        JS_PromiseMarkAsHandled(ctx, result);
        const int MAX_PUMP_ITERATIONS = 1000;
        for (int i = 0; i < MAX_PUMP_ITERATIONS; i++) {
            JSPromiseStateEnum state = JS_PromiseState(ctx, result);
            if (state == JS_PROMISE_FULFILLED) {
                JSValue pr = JS_PromiseResult(ctx, result);
                JS_FreeValue(ctx, result);                /* JS_EVAL_FLAG_ASYNC always wraps the eval result in
                 * `{value: actualResult}`; unwrap it. Mirrors what device's
                 * repl_eval_and_pump does in mik_repl.cpp. */
                if (JS_IsObject(pr)) {
                    JSValue value = JS_GetPropertyStr(ctx, pr, "value");
                    JS_FreeValue(ctx, pr);
                    result = value;
                } else {
                    result = pr;
                }
                break;
            }
            if (state == JS_PROMISE_REJECTED) {
                JSValue reason = JS_PromiseResult(ctx, result);
                JS_FreeValue(ctx, result);
                JS_Throw(ctx, reason);
                result = JS_EXCEPTION;
                break;
            }
            mik__execute_jobs(ctx);
        }
        /* If we exited the loop without settling, the promise is stuck. */
        if (!JS_IsException(result) && JS_IsPromise(result)) {
            JS_FreeValue(ctx, result);
            Napi::Error::New(env, "REPL eval did not settle (timer-driven await?)")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
    }

    if (JS_IsException(result)) {
        MIKValue exc(ctx, JS_GetException(ctx));
        /* QuickJS's `stack` is just the frames (no leading "Name: message"),
         * so we reassemble the full text the way the firmware does for
         * forwarded MSG_EVAL_ERROR — header from name+message, then stack.
         * Without this, the user sees a bare frame list with no clue what
         * actually went wrong. */
        MIKValue name_val(ctx, mik__exc_prop(ctx, exc.get(), "name"));
        MIKValue msg_val(ctx, mik__exc_prop(ctx, exc.get(), "message"));
        MIKValue stack_val(ctx, mik__exc_prop(ctx, exc.get(), "stack"));
        const char* name =
            JS_IsString(name_val.get()) ? JS_ToCString(ctx, name_val.get()) : nullptr;
        const char* msg = JS_IsString(msg_val.get()) ? JS_ToCString(ctx, msg_val.get()) : nullptr;
        const char* stack =
            JS_IsString(stack_val.get()) ? JS_ToCString(ctx, stack_val.get()) : nullptr;

        std::string header;
        if (name && name[0] && msg && msg[0]) {
            header = name;
            header += ": ";
            header += msg;
        } else if (name && name[0]) {
            header = name;
        } else if (msg && msg[0]) {
            header = msg;
        } else {
            const char* str = mik__exc_cstring(ctx, exc.get());
            header = str ? str : "EvalForRepl failed";
            if (str) JS_FreeCString(ctx, str);
        }

        std::string err_msg = header;
        if (stack && stack[0]) {
            err_msg += "\n";
            err_msg += stack;
        }

        if (name) JS_FreeCString(ctx, name);
        if (msg) JS_FreeCString(ctx, msg);
        if (stack) JS_FreeCString(ctx, stack);
        Napi::Error::New(env, err_msg).ThrowAsJavaScriptException();
        return env.Undefined();
    }

    if (JS_IsUndefined(result)) {
        JS_FreeValue(ctx, result);
        return env.Undefined();
    }

    /* Mirror the firmware REPL: stash the value as `globalThis._` so users
     * can refer to the previous result, and inspect it (instead of toString)
     * so objects don't print as "[object Object]". */
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "_", JS_DupValue(ctx, result));
    JS_FreeValue(ctx, global);

    std::string inspected = mik_inspect(ctx, result, depth, false, false);
    JS_FreeValue(ctx, result);
    return Napi::String::New(env, inspected);
}

Napi::Value RuntimeWrap::LoopOnce(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    current_env_ = env;
    if (host_bridge_) host_bridge_->current_env = env;
    int rc = MIK_Loop(mik_rt_);
    return Napi::Number::New(env, rc);
}

/* mik__next_wake_us, with inbound host messages counted as work: they are
 * delivered on the next pass. */
Napi::Value RuntimeWrap::NextWakeUs(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (host_bridge_ && !host_bridge_->inbound_messages.empty()) {
        return Napi::Number::New(env, 0);
    }
    return Napi::Number::New(env, (double)mik__next_wake_us(mik_rt_));
}

void RuntimeWrap::Dispose(const Napi::CallbackInfo& info) {
    if (mik_rt_) {
        MIK_FreeRuntime(mik_rt_);
        mik_rt_ = nullptr;
    }
}

/* ── Virtual module registration ─────────────────────────────────── */

void RuntimeWrap::RegisterModuleSource(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return;
    }

    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        Napi::TypeError::New(env, "name and source must be strings").ThrowAsJavaScriptException();
        return;
    }

    std::string name = info[0].As<Napi::String>().Utf8Value();
    std::string source = info[1].As<Napi::String>().Utf8Value();

    MIK_RegisterVirtualModule(mik_rt_, name.c_str(), source.c_str(), source.size());
}

/* ── Host message channel ────────────────────────────────────────── */

Napi::Value RuntimeWrap::DrainMessages(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();

    if (!host_bridge_) return Napi::Array::New(env, 0);

    auto messages = std::move(host_bridge_->outbound_messages);
    host_bridge_->outbound_messages.clear();

    Napi::Array result = Napi::Array::New(env, messages.size());
    for (size_t i = 0; i < messages.size(); i++) {
        Napi::Object msg = Napi::Object::New(env);
        msg.Set("type", Napi::String::New(env, messages[i].first));
        msg.Set("data", Napi::String::New(env, messages[i].second));
        result[i] = msg;
    }
    return result;
}

/* ── Memory profiling ────────────────────────────────────────────── */

void RuntimeWrap::EnableProfiling(const Napi::CallbackInfo& info) {
    if (mik_rt_) {
        MIK_EnableProfiling(mik_rt_);
    }
}

Napi::Value RuntimeWrap::GetProfile(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) return Napi::Array::New(env, 0);

    size_t count = MIK_GetProfileEntryCount(mik_rt_);
    const MIKProfileEntry* entries = MIK_GetProfileEntries(mik_rt_);

    Napi::Array result = Napi::Array::New(env, count);
    for (size_t i = 0; i < count; i++) {
        Napi::Object entry = Napi::Object::New(env);
        entry.Set("name", Napi::String::New(env, entries[i].name));
        entry.Set("deltaBytes", Napi::Number::New(env, (double)entries[i].delta_bytes));
        entry.Set("order", Napi::Number::New(env, (double)entries[i].order));
        result[i] = entry;
    }
    return result;
}

Napi::Value RuntimeWrap::GetProfileBaseline(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) return Napi::Number::New(env, 0);
    return Napi::Number::New(env, (double)MIK_GetProfileBaseline(mik_rt_));
}

Napi::Value RuntimeWrap::MemoryUsage(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    JSMemoryUsage mem;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mem);
    Napi::Object out = Napi::Object::New(env);
    out.Set("heapUsed", Napi::Number::New(env, (double)mem.malloc_size));
    out.Set("heapTotal", Napi::Number::New(env, (double)mem.malloc_limit));
    return out;
}

void RuntimeWrap::Gc(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return;
    }
    JSContext* ctx = MIK_GetJSContext(mik_rt_);
    JS_RunGC(JS_GetRuntime(ctx));
}

void RuntimeWrap::EnableTestHelpers(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return;
    }
    MIK_EnableTestHelpers(mik_rt_);
}

void RuntimeWrap::PostMessage(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();

    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        Napi::TypeError::New(env, "type and data must be strings").ThrowAsJavaScriptException();
        return;
    }

    std::string type = info[0].As<Napi::String>().Utf8Value();
    std::string data = info[1].As<Napi::String>().Utf8Value();

    if (host_bridge_) {
        host_bridge_->inbound_messages.emplace_back(type, data);
    }
}

/* ── Synchronous RPC handler ─────────────────────────────────────── */

void RuntimeWrap::SetRpcHandler(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();

    if (info.Length() < 1 || !info[0].IsFunction()) {
        Napi::TypeError::New(env, "rpcHandler must be a function").ThrowAsJavaScriptException();
        return;
    }

    if (host_bridge_) {
        host_bridge_->rpc_handler = Napi::Persistent(info[0].As<Napi::Function>());
    }
}

/* ── Preprocessor ────────────────────────────────────────────────── */

char* RuntimeWrap::PreprocessCallback(const char* filename, const char* source, size_t source_len,
                                      size_t* out_len, void* opaque) {
    auto* self = static_cast<RuntimeWrap*>(opaque);
    if (self->preprocess_fn_.IsEmpty() || !self->current_env_) return nullptr;

    Napi::Env env(self->current_env_);
    Napi::HandleScope scope(env);

    /* Called from QuickJS frames (the module loader, MIK_EvalModule): a C++
     * exception must not unwind through them, so a throwing preprocessor fails
     * the load instead. */
    std::string out;
    try {
        Napi::Value result = self->preprocess_fn_.Call(
            {Napi::String::New(env, filename), Napi::String::New(env, source, source_len)});
        if (!result.IsString()) return nullptr;
        out = result.As<Napi::String>().Utf8Value();
    } catch (const Napi::Error& e) {
        JS_ThrowSyntaxError(MIK_GetJSContext(self->mik_rt_), "%s: %s", filename,
                            e.Message().c_str());
        return nullptr;
    }
    *out_len = out.size();
    char* buf = static_cast<char*>(malloc(out.size() + 1));
    memcpy(buf, out.data(), out.size());
    buf[out.size()] = '\0';
    return buf;
}

void RuntimeWrap::SetPreprocessor(const Napi::CallbackInfo& info) {
    Napi::Env env = info.Env();
    if (!mik_rt_) {
        Napi::Error::New(env, "runtime disposed").ThrowAsJavaScriptException();
        return;
    }

    if (info.Length() < 1 || !info[0].IsFunction()) {
        Napi::TypeError::New(env, "preprocessor must be a function").ThrowAsJavaScriptException();
        return;
    }

    preprocess_fn_ = Napi::Persistent(info[0].As<Napi::Function>());
    MIK_SetPreprocessor(mik_rt_, PreprocessCallback, this);
}

/* ── Error handler ───────────────────────────────────────────────── */

/* Appends `s` as a JSON string literal. */
static void mik__json_append_string(std::string& json, const char* s) {
    json += '"';
    for (const char* p = s; *p; p++) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (c == '"' || c == '\\') {
            json += '\\';
            json += *p;
        } else if (c == '\n') {
            json += "\\n";
        } else if (c < 0x20) {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            json += esc;
        } else {
            json += *p;
        }
    }
    json += '"';
}

void RuntimeWrap::ErrorHandlerCallback(JSContext* ctx, JSValue error, void* opaque) {
    auto* self = static_cast<RuntimeWrap*>(opaque);
    if (!self->host_bridge_) return;

    /* Extract name, message, stack from the error value */
    MIKValue name_val(ctx, mik__exc_prop(ctx, error, "name"));
    MIKValue msg_val(ctx, mik__exc_prop(ctx, error, "message"));
    MIKValue stack_val(ctx, mik__exc_prop(ctx, error, "stack"));

    const char* name = JS_IsString(name_val.get()) ? JS_ToCString(ctx, name_val.get()) : nullptr;
    const char* msg = JS_IsString(msg_val.get()) ? JS_ToCString(ctx, msg_val.get()) : nullptr;
    const char* stack =
        JS_IsString(stack_val.get()) ? JS_ToCString(ctx, stack_val.get()) : nullptr;

    std::string json = "{";
    /* If it's not an Error object, stringify the value */
    if (!name && !msg) {
        const char* str = mik__exc_cstring(ctx, error);
        json += "\"message\":";
        mik__json_append_string(json, str ? str : "");
        if (str) JS_FreeCString(ctx, str);
    } else {
        if (name) {
            json += "\"name\":";
            mik__json_append_string(json, name);
        }
        if (msg) {
            if (name) json += ",";
            json += "\"message\":";
            mik__json_append_string(json, msg);
        }
        if (stack) {
            json += ",\"stack\":";
            mik__json_append_string(json, stack);
        }
    }
    json += "}";

    if (name) JS_FreeCString(ctx, name);
    if (msg) JS_FreeCString(ctx, msg);
    if (stack) JS_FreeCString(ctx, stack);

    self->host_bridge_->outbound_messages.emplace_back("error:uncaught", json);
}

/* ── OOM handler ─────────────────────────────────────────────────── */

void RuntimeWrap::OOMHandlerCallback(const MIKOOMEvent* event, void* opaque) {
    auto* self = static_cast<RuntimeWrap*>(opaque);
    if (!self->host_bridge_) return;

    /* Build a small JSON payload by hand — we can't use any QuickJS or
     * Napi machinery here because the JS heap is (very) nearly exhausted
     * and we might be called from inside error-reporting code where
     * allocating a JSValue would recurse. std::string on the C++ heap is
     * fine — that's a separate allocator from QuickJS. Filename is
     * borrowed from the caller (stack in MIK_EvalModule), so we must
     * stringify into a local before returning. */
    const char* phase_name = event->phase == MIK_OOM_PRE_EVAL_WARN   ? "pre-eval-warn"
                             : event->phase == MIK_OOM_POST_EVAL_DETECTED ? "post-eval-detected"
                                                                          : "unknown";

    std::string json = "{\"phase\":\"";
    json += phase_name;
    json += "\",\"filename\":\"";
    for (const char* p = event->filename ? event->filename : ""; *p; p++) {
        if (*p == '"')
            json += "\\\"";
        else if (*p == '\\')
            json += "\\\\";
        else
            json += *p;
    }
    json += "\",\"mallocSize\":";
    json += std::to_string(event->malloc_size);
    json += ",\"mallocLimit\":";
    json += std::to_string(event->malloc_limit);
    json += ",\"headroom\":";
    json += std::to_string(event->headroom);
    json += "}";

    self->host_bridge_->outbound_messages.emplace_back("oom", json);
}

/* Forwards __testEmit() payloads from QuickJS to the host bridge. The
 * payload is already a JSON-stringified test event (e.g. {"e":2,...}) so we
 * push it as-is under the `test` host-message type; consumers (simProcess)
 * map that to the same MSG_TEST TLV the firmware emits in protocol mode. */
void RuntimeWrap::TestEmitHandlerCallback(const char* json, size_t len, void* opaque) {
    auto* self = static_cast<RuntimeWrap*>(opaque);
    if (!self->host_bridge_) return;
    self->host_bridge_->outbound_messages.emplace_back("test", std::string(json, len));
}
