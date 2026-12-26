#include <cstring>
#include <string>
#include <utility>

#include <mikrojs/mikrojs.h>
#include <mikrojs/platform.h>
#include <mikrojs/private.h>
/* utils.h ships C-side CHECK helper macros; drop them so doctest's own
 * CHECK/CHECK_EQ definitions below win without redefinition warnings. */
#include <mikrojs/utils.h>
#undef CHECK
#undef CHECK_EQ
#include <quickjs.h>

#include <doctest.h>

int jsval_as_int32(JSContext* ctx, JSValue val) {
    int32_t num;
    JS_ToInt32(ctx, &num, val);
    JS_FreeValue(ctx, val);
    return num;
}

TEST_CASE("Simple eval works" * doctest::test_suite("runtime")) {
    const auto rt = MIK_NewRuntime();
    const auto ctx = MIK_GetJSContext(rt);
    const char* code = "2+2";
    const auto result = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);

    CHECK(JS_IsNumber(result));
    CHECK(JS_IsEqual(ctx, result, JS_NewNumber(ctx, 4)));

    MIK_FreeRuntime(rt);
}

TEST_CASE("Returns exception upon error" * doctest::test_suite("runtime")) {
    const auto rt = MIK_NewRuntime();
    const auto ctx = MIK_GetJSContext(rt);

    const char* code = "this.will.fail";

    const auto result = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);

    CHECK(JS_IsException(result));
    JS_FreeValue(ctx, result);
    MIK_FreeRuntime(rt);
}

TEST_CASE("Defines setTimeout, clearTimeout, setInterval, clearInterval" * doctest::test_suite("runtime")) {
    const auto rt = MIK_NewRuntime();
    const auto ctx = MIK_GetJSContext(rt);

    auto const eval = [ctx](const char* code) -> JSValue {
        return JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    };

    const char* s;
    s = JS_ToCString(ctx, eval("typeof setTimeout"));
    CHECK_EQ(std::string("function"), std::string(s));
    JS_FreeCString(ctx, s);

    s = JS_ToCString(ctx, eval("typeof clearTimeout"));
    CHECK_EQ(std::string("function"), std::string(s));
    JS_FreeCString(ctx, s);

    s = JS_ToCString(ctx, eval("typeof setInterval"));
    CHECK_EQ(std::string("function"), std::string(s));
    JS_FreeCString(ctx, s);

    s = JS_ToCString(ctx, eval("typeof clearInterval"));
    CHECK_EQ(std::string("function"), std::string(s));
    JS_FreeCString(ctx, s);

    MIK_FreeRuntime(rt);
}

static uint32_t g_random_value;
static int64_t g_boot_us;

TEST_CASE("Math.random and performance.now come from the platform" *
          doctest::test_suite("runtime")) {
    MIKPlatform fake = *MIK_GetPlatform();
    fake.random = [] { return g_random_value; };
    fake.get_boot_us = [] { return g_boot_us; };
    const MIKPlatform* orig = MIK_GetPlatform();
    MIK_SetPlatform(&fake);

    auto eval = [](MIKRuntime* rt, const char* code) {
        JSContext* ctx = MIK_GetJSContext(rt);
        double num = 0;
        JSValue val = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
        CHECK_EQ(JS_ToFloat64(ctx, &num, val), 0);
        JS_FreeValue(ctx, val);
        return num;
    };
    auto first_random = [&](uint32_t value) {
        g_random_value = value;
        MIKRuntime* rt = MIK_NewRuntime();
        double num = eval(rt, "Math.random()");
        MIK_FreeRuntime(rt);
        return num;
    };
    CHECK_EQ(first_random(1), first_random(1));
    CHECK_NE(first_random(1), first_random(2));

    g_boot_us = 5000000;
    MIKRuntime* rt = MIK_NewRuntime();
    g_boot_us += 1500;
    CHECK_EQ(eval(rt, "performance.now()"), 1.5);
    CHECK(eval(rt, "Math.abs(Date.now() - performance.timeOrigin)") < 60000);
    MIK_FreeRuntime(rt);

    MIK_SetPlatform(orig);
}

TEST_CASE("Unhandled rejection calls error handler exactly once" * doctest::test_suite("runtime")) {
    const auto rt = MIK_NewRuntime();
    const auto ctx = MIK_GetJSContext(rt);

    int error_count = 0;
    MIK_SetErrorHandler(rt, [](JSContext*, JSValue, void* opaque) {
        (*static_cast<int*>(opaque))++;
    }, &error_count);

    const char* code = "Promise.reject(new Error('test'))";
    JSValue result = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, result);

    /* Run the loop — should return 1 (error) and stop */
    int rc = MIK_Loop(rt);

    /* The promise rejection fires during execute_jobs inside MIK_Loop.
     * The error handler must be called exactly once, not twice. */
    CHECK_EQ(1, error_count);
    CHECK_EQ(1, rc);

    MIK_FreeRuntime(rt);
}

TEST_CASE("Does not leak memory when running timers" * doctest::test_suite("runtime")) {
    const auto rt = MIK_NewRuntime();
    const auto ctx = MIK_GetJSContext(rt);

    const char* code = R"(
    globalThis.ticks = 0;
    const tick = () => {
        globalThis.ticks++
        setTimeout(() => tick(), 0)
     }
    setTimeout(() => tick(), 0)
  )";

    auto const eval = [ctx](const char* code) -> JSValue {
        return JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    };
    JSValue result = eval(code);

    for (int i = 0; i < 1000; i++) {
        MIK_Loop(rt);
    }
    auto ticks = jsval_as_int32(ctx, eval("globalThis.ticks"));

    CHECK_EQ(1000, ticks);

    JS_FreeValue(ctx, result);
    MIK_FreeRuntime(rt);
}

/* Instrumented platform for the yield tests: a fake boot clock that jumps
 * forward on every read, and a yield counter. Lets the test simulate seconds
 * of continuous job execution in microseconds of real time. */
static int64_t s_fake_boot_us = 0;
static int64_t s_fake_step_us = 0;
static int s_yield_count = 0;

static int64_t fake_get_boot_us(void) {
    s_fake_boot_us += s_fake_step_us;
    return s_fake_boot_us;
}

static void counting_yield(void) {
    s_yield_count++;
}

TEST_CASE("Long promise-job storms yield to the platform periodically" *
          doctest::test_suite("runtime")) {
    /* A chain of already-settled promises drains as one synchronous storm of
     * jobs. On ESP32 that starves the FreeRTOS idle task and sets off the task
     * watchdog, so mik__execute_jobs must call platform->yield() about once
     * per second of continuous work. */
    const MIKPlatform* orig = MIK_GetPlatform();
    MIKPlatform fake = *orig;
    fake.get_boot_us = fake_get_boot_us;
    fake.yield = counting_yield;
    s_fake_boot_us = 1000;
    s_fake_step_us = 300 * 1000; /* every clock read advances 300 ms */
    s_yield_count = 0;
    MIK_SetPlatform(&fake);

    MIKRuntime* rt = MIK_NewRuntime();
    /* The stepping clock would look like a blocked loop to the watchdog. */
    MIKConfig config;
    MIK_DefaultConfig(&config);
    config.blocking_timeout_ms = 0;
    MIK_SetConfig(rt, &config);
    JSContext* ctx = MIK_GetJSContext(rt);
    const char* src =
        "let p = Promise.resolve();"
        "for (let i = 0; i < 30; i++) p = p.then(() => {});";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, result);
    MIK_Loop(rt); /* drains all 30 jobs; ~9 s of fake clock elapse */
    int yields_during_storm = s_yield_count;

    MIK_FreeRuntime(rt);
    MIK_SetPlatform(orig);

    CHECK_MESSAGE(yields_during_storm >= 3,
                  "Expected periodic yields during a long job storm, got "
                      << yields_during_storm);
}

TEST_CASE("Waking after a long idle period does not inject a spurious yield" *
          doctest::test_suite("runtime")) {
    /* The yield interval measures continuous BUSY work. An app that idles
     * between timer wakes must not pay a yield (one ~10 ms tick) on the
     * first job of every wake just because wall-clock time passed while
     * the queue was empty: empty drains re-arm the interval. */
    const MIKPlatform* orig = MIK_GetPlatform();
    MIKPlatform fake = *orig;
    fake.get_boot_us = fake_get_boot_us;
    fake.yield = counting_yield;
    s_fake_boot_us = 1000;
    /* Small per-read step: a single turn's handful of clock reads must
     * stay inside the 1 s interval, while ten idle turns add up to
     * several fake seconds. */
    s_fake_step_us = 200 * 1000;
    s_yield_count = 0;
    MIK_SetPlatform(&fake);

    MIKRuntime* rt = MIK_NewRuntime();
    /* The stepping clock would look like a blocked loop to the watchdog. */
    MIKConfig config;
    MIK_DefaultConfig(&config);
    config.blocking_timeout_ms = 0;
    MIK_SetConfig(rt, &config);
    JSContext* ctx = MIK_GetJSContext(rt);

    /* A short burst to seed the busy-interval timestamp. */
    const char* burst = "Promise.resolve().then(() => {});";
    JSValue r1 = JS_Eval(ctx, burst, strlen(burst), "main.js", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, r1);
    MIK_Loop(rt);
    s_yield_count = 0;

    /* Simulate several seconds of idle: empty MIK_Loop turns while the
     * fake clock marches 0.6 s per read. */
    for (int i = 0; i < 10; i++) {
        MIK_Loop(rt);
    }

    /* First job after the idle stretch must not yield. */
    JSValue r2 = JS_Eval(ctx, burst, strlen(burst), "main.js", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, r2);
    MIK_Loop(rt);

    MIK_FreeRuntime(rt);
    MIK_SetPlatform(orig);

    CHECK_MESSAGE(s_yield_count == 0,
                  "Expected no yield on the first job after idle, got " << s_yield_count);
}

TEST_CASE("Short job bursts do not force a yield" * doctest::test_suite("runtime")) {
    /* With a frozen clock no interval ever elapses; the job drain must not
     * inject yields (and their ~10 ms tick latency) into short bursts. */
    const MIKPlatform* orig = MIK_GetPlatform();
    MIKPlatform fake = *orig;
    fake.get_boot_us = fake_get_boot_us;
    fake.yield = counting_yield;
    s_fake_boot_us = 1000;
    s_fake_step_us = 0;
    s_yield_count = 0;
    MIK_SetPlatform(&fake);

    MIKRuntime* rt = MIK_NewRuntime();
    JSContext* ctx = MIK_GetJSContext(rt);
    const char* src =
        "let p = Promise.resolve();"
        "for (let i = 0; i < 30; i++) p = p.then(() => {});";
    JSValue result = JS_Eval(ctx, src, strlen(src), "main.js", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, result);
    MIK_Loop(rt);
    int yields_during_burst = s_yield_count;

    MIK_FreeRuntime(rt);
    MIK_SetPlatform(orig);

    CHECK_MESSAGE(yields_during_burst == 0,
                  "Expected no yields with no elapsed time, got " << yields_during_burst);
}

TEST_CASE("owned Uint8Array buffers support ArrayBuffer.transfer" * doctest::test_suite("runtime")) {
    const auto rt = MIK_NewRuntime();
    const auto ctx = MIK_GetJSContext(rt);

    /* Buffers handed out via MIK_NewUint8Array (fs reads, UART/UDP/SPI RX)
     * are js_malloc'd with a realloc-capable backing hook; transfer() to a
     * different length must relocate them, not throw "out of memory". */
    uint8_t* data = static_cast<uint8_t*>(js_malloc(ctx, 8));
    REQUIRE(data != nullptr);
    memset(data, 7, 8);
    JSValue ta = MIK_NewUint8Array(ctx, data, 8);
    REQUIRE_FALSE(JS_IsException(ta));
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__ta", ta);
    JS_FreeValue(ctx, g);

    const char* code = "const b = __ta.buffer.transfer(1024); new Uint8Array(b)[0] * 1000 + b.byteLength";
    JSValue result = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_FALSE(JS_IsException(result));
    CHECK(jsval_as_int32(ctx, result) == 8024);

    MIK_FreeRuntime(rt);
}

TEST_CASE("an uncaught throw in a timer callback panics" * doctest::test_suite("runtime")) {
    /* Uncaught errors used to halt only when a promise was in the path: a
     * rejected promise stopped the runtime, the same bug thrown from a
     * callback was reported and the app carried on. One rule now, so a bug's
     * blast radius no longer depends on how it reached the event loop. */
    MIKRuntime* rt = MIK_NewRuntime();
    JSContext* ctx = MIK_GetJSContext(rt);

    const char* code = "setTimeout(() => { throw new Error('boom') }, 0)";
    JSValue rv = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_FALSE(JS_IsException(rv));
    JS_FreeValue(ctx, rv);

    for (int i = 0; i < 50 && !MIK_IsStopRequested(rt); i++) {
        MIK_Loop(rt);
    }
    CHECK(MIK_IsStopRequested(rt));

    MIK_FreeRuntime(rt);
}

TEST_CASE("an uncaught throw in an observable handler panics" * doctest::test_suite("runtime")) {
    /* The observable dispatch boundary defers the re-throw through
     * setTimeout, which used to land in the one path that never halted. It
     * now reaches the same panic as everything else. */
    MIKRuntime* rt = MIK_NewRuntime();
    JSContext* ctx = MIK_GetJSContext(rt);

    const char* code =
        "import {Observable} from 'mikro/observable'\n"
        "new Observable((subscriber) => { subscriber.next(1); subscriber.complete() })\n"
        "  .subscribe(() => { throw new Error('boom') })\n";
    JSValue rv = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_MODULE);
    CHECK_FALSE(JS_IsException(rv));
    JS_FreeValue(ctx, rv);

    for (int i = 0; i < 50 && !MIK_IsStopRequested(rt); i++) {
        MIK_Loop(rt);
    }
    CHECK(MIK_IsStopRequested(rt));

    MIK_FreeRuntime(rt);
}

TEST_CASE("a panic stops the rest of the timers due in the same tick" *
          doctest::test_suite("runtime")) {
    /* Timers due together are independent work. Once one has panicked, the
     * state the others were scheduled against may be broken, so they wait
     * for the restart rather than running against it. */
    MIKRuntime* rt = MIK_NewRuntime();
    JSContext* ctx = MIK_GetJSContext(rt);

    const char* code =
        "globalThis.__ran = ''\n"
        "setTimeout(() => { globalThis.__ran += 'a'; throw new Error('boom') }, 0)\n"
        "setTimeout(() => { globalThis.__ran += 'b' }, 0)\n"
        "setTimeout(() => { globalThis.__ran += 'c' }, 0)\n";
    JSValue rv = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    CHECK_FALSE(JS_IsException(rv));
    JS_FreeValue(ctx, rv);

    for (int i = 0; i < 50 && !MIK_IsStopRequested(rt); i++) {
        MIK_Loop(rt);
    }
    CHECK(MIK_IsStopRequested(rt));

    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ran = JS_GetPropertyStr(ctx, g, "__ran");
    const char* s = JS_ToCString(ctx, ran);
    CHECK(std::string(s ? s : "") == "a");
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, ran);
    JS_FreeValue(ctx, g);

    MIK_FreeRuntime(rt);
}

/* A module can be brought up twice: once by native code that uses its machinery
 * directly, once by the loader when JS imports it. The OTA client is the first
 * such consumer — it drives HTTP from C and never imports native:mikro/http —
 * and a double registration would run that module's destroy twice at teardown. */
TEST_CASE("Registering the same loop consumer twice registers it once" *
          doctest::test_suite("runtime")) {
    auto rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);

    static int consumed = 0;
    static int destroyed = 0;
    consumed = 0;
    destroyed = 0;
    auto consume = [](JSContext*) { consumed++; };
    auto destroy = [](JSContext*) { destroyed++; };

    size_t before = rt->loop_consumers.size();
    MIK_RegisterLoopConsumer(rt, consume, destroy);
    MIK_RegisterLoopConsumer(rt, consume, destroy);
    CHECK(rt->loop_consumers.size() == before + 1);

    MIK_FreeRuntime(rt);
    CHECK(destroyed == 1);
}

namespace {
int g_added_ran = 0;
template <int N>
void added_consumer(JSContext*) {
    g_added_ran++;
}
template <int... N>
void register_added(MIKRuntime* rt, std::integer_sequence<int, N...>) {
    (MIK_RegisterLoopConsumer(rt, added_consumer<N>, nullptr), ...);
}
}  // namespace

/* A consumer's JS can register another consumer (a first UDP bind() from a
 * wifi event); the push_back reallocates the vector the loop walks. */
TEST_CASE("A loop consumer can register more consumers while the loop runs" *
          doctest::test_suite("runtime")) {
    auto rt = MIK_NewRuntime();
    REQUIRE(rt != nullptr);

    static MIKRuntime* s_rt = nullptr;
    static int registering_ran = 0;
    s_rt = rt;
    registering_ran = 0;
    g_added_ran = 0;
    auto registering = [](JSContext*) {
        registering_ran++;
        register_added(s_rt, std::make_integer_sequence<int, 32>{});
    };
    MIK_RegisterLoopConsumer(rt, registering, nullptr);
    /* One entry after it, so the loop reads past the reallocation. */
    MIK_RegisterLoopConsumer(rt, added_consumer<-1>, nullptr);
    rt->loop_consumers.shrink_to_fit();

    MIK_Loop(rt);
    CHECK(registering_ran == 1);
    CHECK(g_added_ran >= 1);
    CHECK(rt->loop_consumers.size() >= 34);

    MIK_FreeRuntime(rt);
}
