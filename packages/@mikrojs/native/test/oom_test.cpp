#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <mikrojs/mikrojs.h>
#include <mikrojs/platform.h>
#include <mikrojs/private.h>
#include <mikrojs/utils.h>
#include <quickjs.h>

#include <doctest.h>

/* Test harness: collect OOM events into a stack-backed vector so we can
 * assert on them after the runtime is done. Handler does only C++ heap
 * work, never touches QuickJS, so it's safe when the JS heap is fully
 * exhausted. */
struct OOMRecorder {
    std::vector<MIKOOMEvent> events;
};

static void record_oom(const MIKOOMEvent* event, void* opaque) {
    auto* recorder = static_cast<OOMRecorder*>(opaque);
    /* Copy the event struct — the caller's storage may be on a C stack
     * frame that pops before the test inspects the recorded events. */
    recorder->events.push_back(*event);
}

static std::string g_panic_out;
static int capture_stderr(const void* buf, size_t len) {
    g_panic_out.append(static_cast<const char*>(buf), len);
    return (int)len;
}
static int panic_read(uint8_t*, size_t, void*) {
    errno = 0;
    return -1;
}
static void panic_write(const void* buf, size_t len, void*) {
    g_panic_out.append(static_cast<const char*>(buf), len);
}

TEST_CASE("mik__panic_oom prints the site and throws the uncatchable OOM error" *
          doctest::test_suite("oom")) {
    MIKPlatform mock = *MIK_GetPlatform();
    mock.stderr_write = capture_stderr;
    const MIKPlatform* orig = MIK_GetPlatform();
    MIK_SetPlatform(&mock);
    g_panic_out.clear();

    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    CHECK(JS_IsException(mik__panic_oom(ctx, "test allocation")));
    CHECK(g_panic_out.find("[panic] out of memory (test allocation)") != std::string::npos);
    REQUIRE(JS_HasException(ctx));
    JSValue exc = JS_GetException(ctx);
    CHECK(JS_IsUncatchableError(exc));
    const char* str = JS_ToCString(ctx, exc);
    CHECK(str != nullptr);
    if (str) {
        CHECK(std::string(str) == "InternalError: out of memory");
        JS_FreeCString(ctx, str);
    }
    JS_FreeValue(ctx, exc);
    /* No REPL attached: the embedder owns the lifecycle, so nothing restarts. */
    CHECK(MIK_IsStopRequested(rt));
    CHECK(rt->restart_at_us == 0);

    MIK_FreeRuntime(rt);
    MIK_SetPlatform(orig);
}

TEST_CASE("mik__panic_oom schedules the onPanic restart when the REPL is attached" *
          doctest::test_suite("oom")) {
    g_panic_out.clear();
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);
    MIKReplTransport transport = {};
    transport.read = panic_read;
    transport.write = panic_write;
    MIK_ProtocolOpen(&transport);
    MIK_ProtocolAttach(rt);

    (void)mik__panic_oom(ctx, "test allocation");
    CHECK(rt->restart_at_us > 0);
    CHECK(g_panic_out.find("out of memory (test allocation)") != std::string::npos);
    CHECK(g_panic_out.find("[panic] restarting in") != std::string::npos);
    JS_FreeValue(ctx, JS_GetException(ctx));

    MIK_ProtocolDetach();
    MIK_ProtocolClose();
    MIK_FreeRuntime(rt);
}

static std::string exception_text(JSContext* ctx, JSValue exc) {
    const char* str = JS_ToCString(ctx, exc);
    std::string text = str ? str : "";
    if (str) JS_FreeCString(ctx, str);
    return text;
}

TEST_CASE("a builtin that fails to load tells absence, other errors and OOM apart" *
          doctest::test_suite("oom")) {
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    mik__throw_builtin_load_error(ctx, "mikro/x");
    JSValue exc = JS_GetException(ctx);
    CHECK(exception_text(ctx, exc) == "TypeError: Failed to resolve module specifier 'mikro/x'");
    JS_FreeValue(ctx, exc);

    JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");
    mik__throw_builtin_load_error(ctx, "mikro/x");
    exc = JS_GetException(ctx);
    CHECK(exception_text(ctx, exc) == "RangeError: Maximum call stack size exceeded");
    JS_FreeValue(ctx, exc);

    /* QuickJS throws null when it has no memory left for an Error. */
    JS_Throw(ctx, JS_NULL);
    mik__throw_builtin_load_error(ctx, "mikro/x");
    exc = JS_GetException(ctx);
    CHECK(JS_IsObject(exc));
    CHECK(JS_VALUE_GET_PTR(exc) == JS_VALUE_GET_PTR(rt->oom_error));
    JS_FreeValue(ctx, exc);

    MIK_FreeRuntime(rt);
}

TEST_CASE("MIK_SetOOMHandler fires on pre-eval headroom warning" *
          doctest::test_suite("oom")) {
    /* Create the runtime unlimited so QuickJS can bootstrap its class
     * tables and atoms (~40-60 KB), then measure current usage and
     * configure the soft cap to leave less than the pre-eval warn
     * threshold of headroom. This is the only way to exercise the
     * warning without crashing during runtime init. */
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    JSMemoryUsage mem_baseline;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mem_baseline);

    /* Leave only 8 KB of headroom — comfortably below the 16 KB warn
     * threshold, but enough room for a trivial module to finish loading
     * and reach the pre-eval check. */
    JS_SetMemoryLimit(JS_GetRuntime(ctx), mem_baseline.malloc_size + 8 * 1024);

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    /* Evaluate a trivial module. The pre-eval check runs inside
     * MIK_EvalModuleContent right after JS_ResolveModule and before
     * JS_EvalFunction, so a single-line module triggers it as long as
     * headroom is already below the threshold. */
    const char* src = "export const x = 1;";
    JSValue result = MIK_EvalModuleContent(ctx, "<test>", src, strlen(src));
    JS_FreeValue(ctx, result);

    CHECK_MESSAGE(!recorder.events.empty(),
                  "Expected OOM handler to fire at least once for pre-eval warning");

    if (!recorder.events.empty()) {
        const auto& event = recorder.events[0];
        CHECK_MESSAGE(event.phase == MIK_OOM_PRE_EVAL_WARN,
                      "Expected phase=MIK_OOM_PRE_EVAL_WARN");
        REQUIRE_MESSAGE(event.filename != nullptr, "Expected filename to be non-null");
        CHECK_MESSAGE(strcmp(event.filename, "<test>") == 0,
                      "Expected filename to be the module being evaluated");
        CHECK_MESSAGE(event.malloc_size > 0, "Expected some heap to be used");
        CHECK_MESSAGE(event.headroom < 16 * 1024,
                      "Expected headroom below the 16 KB pre-eval warn threshold");
    }

    /* MIK_ConsumeOOMFlag should also have been set and should report true
     * exactly once. */
    CHECK_MESSAGE(MIK_ConsumeOOMFlag(rt), "Expected OOM flag to be set");
    CHECK_MESSAGE(!MIK_ConsumeOOMFlag(rt),
                  "Expected OOM flag to be cleared on consume (second call returns false)");

    MIK_FreeRuntime(rt);
}

TEST_CASE("MIK_ConsumeOOMFlag works without a handler registered" *
          doctest::test_suite("oom")) {
    /* Flag-only consumers should work even if no MIK_SetOOMHandler was
     * ever called. This is the polling-only access pattern. */
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    JSMemoryUsage mem_baseline;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &mem_baseline);
    JS_SetMemoryLimit(JS_GetRuntime(ctx), mem_baseline.malloc_size + 8 * 1024);

    /* No MIK_SetOOMHandler call — rely entirely on the flag. */
    const char* src = "export const x = 1;";
    JSValue result = MIK_EvalModuleContent(ctx, "<test>", src, strlen(src));
    JS_FreeValue(ctx, result);

    CHECK_MESSAGE(MIK_ConsumeOOMFlag(rt),
                  "Expected OOM flag to be set even without a handler");

    MIK_FreeRuntime(rt);
}

TEST_CASE("No OOM event when memory limit is generous" * doctest::test_suite("oom")) {
    /* Sanity: with a 16 MB limit, a trivial module should NOT trigger the
     * pre-eval check. If this fires, the threshold is too aggressive and
     * normal apps would spam false positives. */
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);
    JS_SetMemoryLimit(JS_GetRuntime(ctx), 16 * 1024 * 1024);

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    const char* src = "export const x = 1;";
    JSValue result = MIK_EvalModuleContent(ctx, "<test>", src, strlen(src));
    JS_FreeValue(ctx, result);

    CHECK_MESSAGE(recorder.events.empty(),
                  "Expected no OOM events with a generous (16 MB) memory limit");
    CHECK_MESSAGE(!MIK_ConsumeOOMFlag(rt), "Expected OOM flag to be clear");

    MIK_FreeRuntime(rt);
}

static size_t fake_low_sys_free(void) {
    return 4 * 1024;
}

TEST_CASE("Pre-eval warning fires when system heap is the tighter ceiling" *
          doctest::test_suite("oom")) {
    /* The malloc limit is fixed at runtime creation, but native code shares
     * the physical heap and can leave less than the accounting limit
     * promises. The pre-eval check must warn on the tighter of the two: a
     * generous 16 MB limit with only 4 KB of system heap should still fire,
     * with the event carrying the system figure. */
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);
    JS_SetMemoryLimit(JS_GetRuntime(ctx), 16 * 1024 * 1024);

    const MIKPlatform* orig = MIK_GetPlatform();
    MIKPlatform fake = *orig;
    fake.get_free_system_mem = fake_low_sys_free;
    MIK_SetPlatform(&fake);

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    const char* src = "export const x = 1;";
    JSValue result = MIK_EvalModuleContent(ctx, "<test>", src, strlen(src));
    JS_FreeValue(ctx, result);

    MIK_SetPlatform(orig);

    REQUIRE_MESSAGE(!recorder.events.empty(),
                    "Expected OOM handler to fire when system heap is low");
    CHECK_MESSAGE(recorder.events[0].phase == MIK_OOM_PRE_EVAL_WARN,
                  "Expected phase=MIK_OOM_PRE_EVAL_WARN");
    CHECK_MESSAGE(recorder.events[0].headroom == 4 * 1024,
                  "Expected the event to carry the system free figure, not the "
                  "accounting figure");

    MIK_FreeRuntime(rt);
}

TEST_CASE("Cycle GC fires before a mem_limit below the QuickJS default threshold" *
          doctest::test_suite("oom")) {
    /* QuickJS's automatic cycle collector only runs once the heap crosses
     * the GC threshold (256 KB default), and allocations fail hard against
     * the memory limit without a GC retry. With a mem_limit below 256 KB
     * (the norm on no-PSRAM chips), cyclic garbage would accumulate
     * straight into OOM unless runtime creation caps the threshold below
     * the limit. This builds ~480 KB of cyclic garbage under a ~192 KB
     * limit; it only survives if the collector fires along the way. */
    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    options.mem_limit = 192 * 1024;
    MIKRuntime* rt = MIK_NewRuntimeOptions(&options);
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    /* The threshold cap is the fix's contract: below the limit, with margin
     * for garbage created between trigger checks. */
    CHECK_MESSAGE(JS_GetGCThreshold(JS_GetRuntime(ctx)) < (size_t)options.mem_limit,
                  "Expected GC threshold to be capped below mem_limit at creation");

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    /* Each iteration leaks one a<->b reference cycle pinning a 1 KB buffer.
     * Refcounting alone never frees these; only the cycle collector can. */
    const char* src =
        "for (let i = 0; i < 400; i++) {\n"
        "  const a = { buf: new ArrayBuffer(1024) };\n"
        "  const b = { a };\n"
        "  a.b = b;\n"
        "}\n"
        "export const ok = true;\n";
    JSValue result = MIK_EvalModuleContent(ctx, "<cycles>", src, strlen(src));
    /* Module evaluation returns a promise; an OOM during top-level
     * execution rejects it rather than raising a synchronous exception. */
    CHECK_MESSAGE(!JS_IsException(result), "Expected module compilation to succeed");
    CHECK_MESSAGE(JS_PromiseState(ctx, result) == JS_PROMISE_FULFILLED,
                  "Expected cyclic garbage to be collected before the memory limit");
    JS_FreeValue(ctx, result);
    if (JS_HasException(ctx)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }

    CHECK_MESSAGE(recorder.events.empty(), "Expected no OOM events");
    CHECK_MESSAGE(!MIK_ConsumeOOMFlag(rt), "Expected OOM flag to be clear");

    MIK_FreeRuntime(rt);
}

TEST_CASE("Cycle GC keeps firing when the threshold re-arm would exceed mem_limit" *
          doctest::test_suite("oom")) {
    /* After every pass QuickJS re-arms the GC threshold to 1.5x the live
     * size with no upper bound. With live data at ~3/4 of mem_limit, the
     * first mid-job GC would re-arm past the limit, and the rest of that
     * same job then allocates cyclic garbage straight into the hard limit:
     * the per-job re-clamp in mik__execute_jobs never runs inside a job.
     * This pins the in-engine cap (quickjs patch 0003): the ballast holds
     * live size at ~3/4 of the limit, then one synchronous eval leaks
     * ~480 KB of cycles that only survive if the collector keeps firing.
     * Unlike the storm test above, nothing here yields between leaks, so
     * the between-jobs clamp cannot mask a missing cap. */
    size_t base_size = 0;
    {
        MIKRunOptions probe_options;
        MIK_DefaultOptions(&probe_options);
        MIKRuntime* probe = MIK_NewRuntimeOptions(&probe_options);
        REQUIRE(probe != nullptr);
        JSMemoryUsage usage;
        JS_ComputeMemoryUsage(JS_GetRuntime(MIK_GetJSContext(probe)), &usage);
        base_size = (size_t)usage.malloc_size;
        MIK_FreeRuntime(probe);
    }

    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    options.mem_limit = (int)(base_size + 200 * 1024);
    MIKRuntime* rt = MIK_NewRuntimeOptions(&options);
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    /* Ballast ~140 KB over base puts live size around 3/4 of the limit:
     * an uncapped re-arm (1.5x live) lands above the limit for any base
     * size, while the cap (limit - limit/8) stays above live so the
     * collector still has room to operate. All in ONE eval. */
    const char* src =
        "globalThis.live = Array.from({length: 140}, () => new ArrayBuffer(1024));\n"
        "for (let i = 0; i < 400; i++) {\n"
        "  const a = { buf: new ArrayBuffer(1024) };\n"
        "  const b = { a };\n"
        "  a.b = b;\n"
        "}\n"
        "globalThis.leakDone = true;\n";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_MESSAGE(!JS_IsException(result), "Expected the leaking job to finish without OOM");
    JS_FreeValue(ctx, result);
    if (JS_HasException(ctx)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue done = JS_GetPropertyStr(ctx, global, "leakDone");
    CHECK_MESSAGE(JS_ToBool(ctx, done) == 1,
                  "Expected cyclic garbage to be collected before the memory limit");
    JS_FreeValue(ctx, done);
    JS_FreeValue(ctx, global);
    CHECK_MESSAGE(recorder.events.empty(), "Expected no OOM events");
    CHECK_MESSAGE(!MIK_ConsumeOOMFlag(rt), "Expected OOM flag to be clear");

    MIK_FreeRuntime(rt);
}

TEST_CASE("Cycle GC keeps firing within a single long job storm" * doctest::test_suite("oom")) {
    /* QuickJS raises the GC threshold to 1.5x live size after every GC
     * pass. With live data >= ~2/3 of mem_limit (the norm on esp32c3),
     * one mid-turn GC pushes the threshold past the limit, and without a
     * re-clamp between jobs the rest of that same turn allocates cyclic
     * garbage straight into the hard limit. The per-job re-clamp in
     * mik__execute_jobs is what this pins: the setup retains ~130 KB
     * (90 ArrayBuffer ballast plus the 60-promise chain) above the
     * measured base runtime size, leaving ~70 KB that a 60-job storm
     * leaking ~4 KB of cycles each overruns unless GC keeps firing.
     * The limit is derived from a probe runtime because an absolute
     * limit is not portable: glibc and macOS account different usable
     * sizes for the same workload. */
    size_t base_size = 0;
    {
        MIKRunOptions probe_options;
        MIK_DefaultOptions(&probe_options);
        MIKRuntime* probe = MIK_NewRuntimeOptions(&probe_options);
        REQUIRE(probe != nullptr);
        JSMemoryUsage usage;
        JS_ComputeMemoryUsage(JS_GetRuntime(MIK_GetJSContext(probe)), &usage);
        base_size = (size_t)usage.malloc_size;
        MIK_FreeRuntime(probe);
    }

    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    options.mem_limit = (int)(base_size + 200 * 1024);
    MIKRuntime* rt = MIK_NewRuntimeOptions(&options);
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    const char* src =
        "globalThis.live = Array.from({length: 90}, () => new ArrayBuffer(1024));\n"
        "let p = Promise.resolve();\n"
        "for (let i = 0; i < 60; i++) {\n"
        "  p = p.then(() => {\n"
        "    for (let j = 0; j < 4; j++) {\n"
        "      const a = { buf: new ArrayBuffer(1024) };\n"
        "      const b = { a };\n"
        "      a.b = b;\n"
        "    }\n"
        "  });\n"
        "}\n"
        "p.then(() => { globalThis.stormDone = true; });\n";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_MESSAGE(!JS_IsException(result), "Expected storm setup to evaluate");
    JS_FreeValue(ctx, result);

    /* One MIK_Loop turn drains the whole chain. */
    MIK_Loop(rt);

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue done = JS_GetPropertyStr(ctx, global, "stormDone");
    CHECK_MESSAGE(JS_ToBool(ctx, done) == 1,
                  "Expected the storm to finish without an OOM rejection");
    JS_FreeValue(ctx, done);
    JS_FreeValue(ctx, global);
    CHECK_MESSAGE(recorder.events.empty(), "Expected no OOM events during the storm");
    CHECK_MESSAGE(!MIK_ConsumeOOMFlag(rt), "Expected OOM flag to be clear");

    MIK_FreeRuntime(rt);
}

TEST_CASE("MIK_Loop re-clamps the GC threshold after adaptive growth" *
          doctest::test_suite("oom")) {
    /* After every GC pass QuickJS raises the threshold to 1.5x the live
     * size, which can push it back above mem_limit and silently re-disable
     * automatic collection. MIK_Loop must pull it back under the limit. */
    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    options.mem_limit = 192 * 1024;
    MIKRuntime* rt = MIK_NewRuntimeOptions(&options);
    REQUIRE(rt != nullptr);
    JSRuntime* js_rt = JS_GetRuntime(MIK_GetJSContext(rt));

    /* Simulate the post-GC adaptive update overshooting the limit. */
    JS_SetGCThreshold(js_rt, 10 * 1024 * 1024);
    MIK_Loop(rt);
    CHECK_MESSAGE(JS_GetGCThreshold(js_rt) < (size_t)options.mem_limit,
                  "Expected MIK_Loop to re-clamp the GC threshold below mem_limit");

    MIK_FreeRuntime(rt);
}

TEST_CASE("GC threshold untouched when mem_limit is 0 (unlimited)" *
          doctest::test_suite("oom")) {
    /* Hosts (Node addon, tests) run unlimited; the QuickJS default
     * threshold must stay in effect there. */
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSRuntime* js_rt = JS_GetRuntime(MIK_GetJSContext(rt));
    /* Compare against a vanilla runtime's default rather than pinning the
     * upstream constant, so a quickjs-ng bump that retunes the default
     * doesn't fail this test while mikrojs behavior is still correct. */
    JSRuntime* vanilla = JS_NewRuntime();
    size_t vanilla_threshold = JS_GetGCThreshold(vanilla);
    JS_FreeRuntime(vanilla);
    CHECK_MESSAGE(JS_GetGCThreshold(js_rt) == vanilla_threshold,
                  "Expected the QuickJS default GC threshold with no mem_limit");
    MIK_FreeRuntime(rt);
}

static bool global_flag(JSContext* ctx, const char* name) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue value = JS_GetPropertyStr(ctx, global, name);
    bool flag = JS_ToBool(ctx, value) == 1;
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, global);
    return flag;
}

TEST_CASE("JS out-of-memory skips try/catch and finally" * doctest::test_suite("oom")) {
    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    options.mem_limit = 512 * 1024;
    MIKRuntime* rt = MIK_NewRuntimeOptions(&options);
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    /* One allocation past the limit, not a loop of small ones: a nearly full
     * heap can't allocate the OOM error, and quickjs then throws a catchable
     * null. */
    const char* src =
        "(() => {\n"
        "  const hog = [];\n"
        "  try {\n"
        "    hog.push(new ArrayBuffer(1024 * 1024));\n"
        "  } catch {\n"
        "    globalThis.caught = true;\n"
        "  } finally {\n"
        "    globalThis.finallyRan = true;\n"
        "  }\n"
        "})();\n";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    REQUIRE(JS_IsException(result));
    JSValue exc = JS_GetException(ctx);
    CHECK(JS_IsUncatchableError(exc));
    JS_FreeValue(ctx, exc);
    CHECK_FALSE(global_flag(ctx, "caught"));
    CHECK_FALSE(global_flag(ctx, "finallyRan"));

    /* The hog died with its frame, so the runtime is usable again. */
    const char* after = "globalThis.alive = true;";
    result = JS_Eval(ctx, after, strlen(after), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_FALSE(JS_IsException(result));
    JS_FreeValue(ctx, result);
    CHECK(global_flag(ctx, "alive"));

    MIK_FreeRuntime(rt);
}

TEST_CASE("JS out-of-memory after an await ends as an unhandled rejection" *
          doctest::test_suite("oom")) {
    /* An async loop with a catch-all around its body, like the HTTP server's
     * serve loop: the catch must not run, and the rejection stops the app. */
    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    options.mem_limit = 512 * 1024;
    MIKRuntime* rt = MIK_NewRuntimeOptions(&options);
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    int error_count = 0;
    MIK_SetErrorHandler(
        rt, [](JSContext*, JSValue, void* opaque) { (*static_cast<int*>(opaque))++; },
        &error_count);

    const char* src =
        "(async () => {\n"
        "  const hog = [];\n"
        "  try {\n"
        "    await null;\n"
        "    hog.push(new ArrayBuffer(1024 * 1024));\n"
        "  } catch {\n"
        "    globalThis.caught = true;\n"
        "  }\n"
        "})();\n";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_FALSE(JS_IsException(result));
    JS_FreeValue(ctx, result);

    CHECK_EQ(1, MIK_Loop(rt));
    CHECK_EQ(1, error_count);
    CHECK_FALSE(global_flag(ctx, "caught"));

    MIK_FreeRuntime(rt);
}

TEST_CASE("Stack overflow stays catchable" * doctest::test_suite("oom")) {
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext* ctx = MIK_GetJSContext(rt);

    const char* src =
        "function recurse() { recurse(); }\n"
        "try { recurse(); } catch (e) { globalThis.caught = e instanceof RangeError; }\n";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_FALSE(JS_IsException(result));
    JS_FreeValue(ctx, result);
    CHECK(global_flag(ctx, "caught"));

    MIK_FreeRuntime(rt);
}

TEST_CASE("No OOM event when mem_limit is 0 (unlimited)" * doctest::test_suite("oom")) {
    /* mem_limit == 0 means no soft cap. The pre-eval check should
     * short-circuit and never fire. */
    MIKRuntime* rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);

    OOMRecorder recorder;
    MIK_SetOOMHandler(rt, record_oom, &recorder);

    JSContext* ctx = MIK_GetJSContext(rt);
    const char* src = "export const x = 1;";
    JSValue result = MIK_EvalModuleContent(ctx, "<test>", src, strlen(src));
    JS_FreeValue(ctx, result);

    CHECK_MESSAGE(recorder.events.empty(),
                  "Expected no OOM events when mem_limit is 0 (unlimited)");

    MIK_FreeRuntime(rt);
}
