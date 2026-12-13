#include <unistd.h>

#include <atomic>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "mik_http_internal.h"
#include "mikrojs.h"
#include "mikrojs/value.h"
#include "private.h"
#include "quickjs.h"
#include "unity.h"
#include "utils.h"

/* Access HTTP state and consume function from mik_http.cpp */
extern int mik__http_slot;
extern void mik__http_consume(JSContext* ctx);

static inline MIKHttpState*& mik__http(MIKRuntime* r) {
    return reinterpret_cast<MIKHttpState*&>(r->module_data[mik__http_slot]);
}

/* ── Test helpers ─────────────────────────────────────────────────── */

/*
 * IMPORTANT: Unity's TEST_ASSERT_* macros use longjmp on failure, which
 * skips any cleanup after the assertion. To avoid leaking the entire
 * runtime on a test failure, we structure every test as:
 *
 *   1. setup() + test work
 *   2. extract observed values into C locals (int, string copy, etc.)
 *   3. teardown()
 *   4. TEST_ASSERT_* against the extracted locals
 *
 * See fs_js_test.cpp for the same convention.
 */

static MIKRuntime* rt;
static JSContext* ctx;

static void setup() {
    rt = MIK_NewRuntime();
    ctx = MIK_GetJSContext(rt);
}

static void ensure_http_initialized() {
    const char* code = "import { request } from 'native:mikro/http';";
    JSValue ret = MIK_EvalModuleContent(ctx, "mikro/test", code, strlen(code));
    if (!JS_IsException(ret)) {
        JS_FreeValue(ctx, ret);
        mik__execute_jobs(ctx);
    }
}

static void teardown() { MIK_FreeRuntime(rt); }

static JSValue eval_module(const char* code) {
    JSValue ret = MIK_EvalModuleContent(ctx, "mikro/test", code, strlen(code));
    if (!JS_IsException(ret)) {
        JS_FreeValue(ctx, ret);
        mik__execute_jobs(ctx);
    }
    return ret;
}

static void push_headers(uint32_t id, int status, MIKHttpHeader* headers, size_t header_count) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_HEADERS;
    m.status = status;
    m.headers = headers;
    m.header_count = header_count;
    xQueueSend(mik__http(rt)->result_queue, &m, 0);
}

static void push_chunk(uint32_t id, const char* s) {
    size_t n = strlen(s);
    uint8_t* data = static_cast<uint8_t*>(malloc(n));
    memcpy(data, s, n);
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_CHUNK;
    m.chunk_data = data;
    m.chunk_len = n;
    xSemaphoreTake(mik__http(rt)->inflight, 0);
    xQueueSend(mik__http(rt)->result_queue, &m, 0);
}

static void push_end(uint32_t id) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_END;
    xQueueSend(mik__http(rt)->result_queue, &m, 0);
}

static void push_error(uint32_t id, const char* err_msg, bool cancelled = false) {
    MIKHttpMsg m = {};
    m.id = id;
    m.kind = MIK_HTTP_MSG_ERROR;
    m.is_cancelled = cancelled;
    m.error_message = strdup(err_msg);
    xQueueSend(mik__http(rt)->result_queue, &m, 0);
}

/* Copy a JS string property from globalThis into a caller-provided buffer.
 * Used when we need to extract a value before teardown so TEST_ASSERT can
 * run safely after cleanup. */
static void read_global_string(const char* key, char* out, size_t out_len) {
    MIKValue global(ctx, JS_GetGlobalObject(ctx));
    MIKValue v(ctx, JS_GetPropertyStr(ctx, global.get(), key));
    const char* s = JS_ToCString(ctx, v.get());
    if (s) {
        strncpy(out, s, out_len - 1);
        out[out_len - 1] = '\0';
        JS_FreeCString(ctx, s);
    } else {
        out[0] = '\0';
    }
}

static int32_t read_global_int(const char* key) {
    MIKValue global(ctx, JS_GetGlobalObject(ctx));
    MIKValue v(ctx, JS_GetPropertyStr(ctx, global.get(), key));
    int32_t n = 0;
    JS_ToInt32(ctx, &n, v.get());
    return n;
}

static bool read_global_bool(const char* key) {
    MIKValue global(ctx, JS_GetGlobalObject(ctx));
    MIKValue v(ctx, JS_GetPropertyStr(ctx, global.get(), key));
    bool b = JS_ToBool(ctx, v.get());
    return b;
}

/* ── Module structure tests ───────────────────────────────────────── */

TEST_CASE("native:mikro/http exports request, nextMessage, cancel", "[http]") {
    setup();

    JSValue ret = eval_module(R"(
        import { request, nextMessage, cancel } from "native:mikro/http";
        globalThis.__requestType = typeof request;
        globalThis.__nextType = typeof nextMessage;
        globalThis.__cancelType = typeof cancel;
    )");
    bool evalOk = !JS_IsException(ret);

    char types[3][32] = {};
    read_global_string("__requestType", types[0], sizeof(types[0]));
    read_global_string("__nextType", types[1], sizeof(types[1]));
    read_global_string("__cancelType", types[2], sizeof(types[2]));

    teardown();

    TEST_ASSERT_TRUE_MESSAGE(evalOk, "Module eval should not throw");
    TEST_ASSERT_EQUAL_STRING("function", types[0]);
    TEST_ASSERT_EQUAL_STRING("function", types[1]);
    TEST_ASSERT_EQUAL_STRING("function", types[2]);
}

TEST_CASE("native:mikro/http cannot be imported from non-internal module", "[http]") {
    setup();
    const char* code = R"(
        import { request } from "native:mikro/http";
    )";
    JSValue ret = MIK_EvalModuleContent(ctx, "/user/app.js", code, strlen(code));
    bool wasException = JS_IsException(ret);
    if (wasException) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
    teardown();

    TEST_ASSERT_TRUE_MESSAGE(wasException,
                             "Importing native:mikro/http from user module should fail");
}

TEST_CASE("http state is lazily initialized", "[http]") {
    setup();
    bool nullBeforeImport = (mik__http(rt) == nullptr);
    ensure_http_initialized();
    bool notNullAfterImport = (mik__http(rt) != nullptr);
    bool queueOk = notNullAfterImport && (mik__http(rt)->result_queue != nullptr);
    bool inflightOk = notNullAfterImport && (mik__http(rt)->inflight != nullptr);
    size_t pendingCount = notNullAfterImport ? mik__http(rt)->pending_count : 999;
    teardown();

    TEST_ASSERT_TRUE_MESSAGE(nullBeforeImport, "HTTP state should not exist before import");
    TEST_ASSERT_TRUE_MESSAGE(notNullAfterImport,
                             "HTTP state should be initialized after import");
    TEST_ASSERT_TRUE(queueOk);
    TEST_ASSERT_TRUE(inflightOk);
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "No pending requests initially");
}

TEST_CASE("http consume with no messages is a no-op", "[http]") {
    setup();
    ensure_http_initialized();
    mik__http_consume(ctx);
    size_t pendingCount = mik__http(rt)->pending_count;
    teardown();

    TEST_ASSERT_EQUAL(0, pendingCount);
}

/* ── Streaming protocol tests ─────────────────────────────────────── */

/* Seed a pending entry that isn't backed by a real background task.
 * `conn` is intentionally null so `mik__http_destroy`
 * doesn't wait for a terminator message that will never arrive.
 * Tests that exercise the cancel path allocate it themselves. */
static JSValue seed_pending(uint32_t* out_id) {
    MIKHttpPending pending = {};
    pending.id = mik__http(rt)->next_id++;
    JSValue headers_promise = MIK_InitPromise(ctx, &pending.headers_promise);
    mik__http(rt)->pending[mik__http(rt)->pending_count++] = pending;
    *out_id = pending.id;
    return headers_promise;
}

TEST_CASE("headers message resolves headers promise with status and pairs", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id;
    {
        MIKValue headers_promise(ctx, seed_pending(&id));
        MIKValue global(ctx, JS_GetGlobalObject(ctx));
        JS_SetPropertyStr(ctx, global.get(), "__hp", JS_DupValue(ctx, headers_promise.get()));
    }

    eval_module(R"(
        globalThis.__status = -1;
        globalThis.__headerKey = "";
        globalThis.__hp.then((r) => {
            globalThis.__status = r.value.status;
            if (r.value.headers.length > 0) globalThis.__headerKey = r.value.headers[0][0];
        });
    )");

    auto* hdrs = static_cast<MIKHttpHeader*>(malloc(sizeof(MIKHttpHeader)));
    hdrs[0].key = strdup("Content-Type");
    hdrs[0].value = strdup("text/plain");
    push_headers(id, 200, hdrs, 1);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);

    int32_t status = read_global_int("__status");
    char headerKey[64];
    read_global_string("__headerKey", headerKey, sizeof(headerKey));

    push_end(id);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);
    teardown();

    TEST_ASSERT_EQUAL_INT32_MESSAGE(200, status, "headers promise delivers status");
    TEST_ASSERT_EQUAL_STRING("Content-Type", headerKey);
}

TEST_CASE("nextMessage delivers buffered chunks in order", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id;
    JSValue headers_promise = seed_pending(&id);
    JS_FreeValue(ctx, headers_promise);

    char code[512];
    snprintf(code, sizeof(code),
             "import { nextMessage } from 'native:mikro/http';"
             "globalThis.__body = '';"
             "(async () => {"
             "  for (;;) {"
             "    const m = await nextMessage(%u);"
             "    if (m.kind === 'chunk') globalThis.__body += new TextDecoder().decode(m.data);"
             "    else break;"
             "  }"
             "})();",
             id);
    eval_module(code);

    push_headers(id, 200, nullptr, 0);
    push_chunk(id, "Hello, ");
    push_chunk(id, "world");
    push_end(id);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);

    char body[64];
    read_global_string("__body", body, sizeof(body));
    size_t pendingCount = mik__http(rt)->pending_count;
    teardown();

    TEST_ASSERT_EQUAL_STRING_MESSAGE("Hello, world", body, "chunks concat in order");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "pending cleared after END delivered");
}

TEST_CASE("error message surfaces kind/cancelled/message fields", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id;
    JSValue headers_promise = seed_pending(&id);
    JS_FreeValue(ctx, headers_promise);

    char code[512];
    snprintf(code, sizeof(code),
             "import { nextMessage } from 'native:mikro/http';"
             "globalThis.__kind = '';"
             "globalThis.__cancelled = null;"
             "globalThis.__message = '';"
             "(async () => {"
             "  const m = await nextMessage(%u);"
             "  globalThis.__kind = m.kind;"
             "  if (m.kind === 'error') {"
             "    globalThis.__cancelled = m.cancelled;"
             "    globalThis.__message = m.message;"
             "  }"
             "})();",
             id);
    eval_module(code);

    push_headers(id, 200, nullptr, 0);
    push_error(id, "connection reset", /*cancelled=*/false);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);

    char kind[32];
    char message[64];
    read_global_string("__kind", kind, sizeof(kind));
    read_global_string("__message", message, sizeof(message));
    size_t pendingCount = mik__http(rt)->pending_count;
    teardown();

    TEST_ASSERT_EQUAL_STRING("error", kind);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("connection reset", message,
                                     "error message carried through to JS");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "pending cleared after error");
}

TEST_CASE("error before headers resolves headers promise with failure", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id;
    {
        MIKValue headers_promise(ctx, seed_pending(&id));
        MIKValue global(ctx, JS_GetGlobalObject(ctx));
        JS_SetPropertyStr(ctx, global.get(), "__hp", JS_DupValue(ctx, headers_promise.get()));
    }

    /* Native error is a {name, message} tag; the pre-headers error path
     * emits "Network" (or "Aborted" when cancelled). */
    eval_module(R"(
        globalThis.__ok = "pending";
        globalThis.__errorName = "";
        globalThis.__hp.then((r) => {
            globalThis.__ok = r.ok ? "true" : "false";
            if (!r.ok) globalThis.__errorName = r.error.name;
        });
    )");

    push_error(id, "connection refused", /*cancelled=*/false);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);

    char ok[16];
    char errorName[32];
    read_global_string("__ok", ok, sizeof(ok));
    read_global_string("__errorName", errorName, sizeof(errorName));
    size_t pendingCount = mik__http(rt)->pending_count;
    teardown();

    TEST_ASSERT_EQUAL_STRING_MESSAGE(
        "false", ok, "headers promise resolves with ok=false on pre-headers error");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("Network", errorName,
                                     "error name is Network for non-cancelled failure");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "pending dropped after pre-headers error");
}

TEST_CASE("error before headers also resolves pending nextMessage", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id;
    {
        MIKValue headers_promise(ctx, seed_pending(&id));
        MIKValue global(ctx, JS_GetGlobalObject(ctx));
        JS_SetPropertyStr(ctx, global.get(), "__hp", JS_DupValue(ctx, headers_promise.get()));
    }

    /* Caller awaits nextMessage before awaiting headers — unusual but
     * defensible. Pre-headers error must resolve both, or the async
     * nextMessage hangs and JSValues leak. */
    char code[512];
    snprintf(code, sizeof(code),
             "import { nextMessage } from 'native:mikro/http';"
             "globalThis.__headersOk = null;"
             "globalThis.__nextKind = '';"
             "globalThis.__hp.then((r) => { globalThis.__headersOk = r.ok; });"
             "(async () => {"
             "  const m = await nextMessage(%u);"
             "  globalThis.__nextKind = m.kind;"
             "})();",
             id);
    eval_module(code);

    push_error(id, "DNS failure", /*cancelled=*/false);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);

    bool headersOk = read_global_bool("__headersOk");
    char nextKind[32];
    read_global_string("__nextKind", nextKind, sizeof(nextKind));
    size_t pendingCount = mik__http(rt)->pending_count;
    teardown();

    TEST_ASSERT_FALSE_MESSAGE(headersOk, "headers resolved with ok=false");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("error", nextKind, "nextMessage resolved with error kind");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "pending dropped");
}

TEST_CASE("cancel sets the pending cancelled flag", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id;
    JSValue headers_promise = seed_pending(&id);
    JS_FreeValue(ctx, headers_promise);

    MIKHttpPending* p = nullptr;
    for (size_t i = 0; i < mik__http(rt)->pending_count; i++) {
        if (mik__http(rt)->pending[i].id == id) p = &mik__http(rt)->pending[i];
    }
    bool foundPending = (p != nullptr);
    /* Allocate the conn that a real background task would share.
     * Ownership transfers to the pending entry: mik__pending_drop (called
     * from the ERROR-before-HEADERS path in mik__http_consume below) will
     * free it. Do not delete it from the test. */
    auto* conn = new MIKHttpConn;
    if (p) p->conn = conn;

    /* JS calls cancel(id) and also awaits nextMessage so the pending entry
     * drains cleanly once we simulate the task's ERROR response. */
    char code[512];
    snprintf(code, sizeof(code),
             "import { cancel, nextMessage } from 'native:mikro/http';"
             "cancel(%u);"
             "(async () => { await nextMessage(%u); })();",
             id, id);
    eval_module(code);
    bool flagAfterCancel = conn->cancelled.load();

    /* Simulate the task posting an error after seeing the cancelled flag.
     * consume resolves via the pre-headers-error path and drops the pending. */
    push_error(id, "cancelled", true);
    mik__http_consume(ctx);
    mik__execute_jobs(ctx);

    size_t pendingCount = mik__http(rt)->pending_count;
    teardown();

    TEST_ASSERT_TRUE(foundPending);
    TEST_ASSERT_TRUE_MESSAGE(flagAfterCancel, "cancel sets the shared flag");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "pending dropped after cancellation settles");
}

/* ── Native sink (OTA client) ─────────────────────────────────────── */

static int native_done_calls;
static int native_done_status;
static char native_done_error[64];

static void native_sink_done(void*, int status, const char* error_msg) {
    native_done_calls++;
    native_done_status = status;
    snprintf(native_done_error, sizeof(native_done_error), "%s", error_msg ? error_msg : "");
}

/* Install a native pending whose deadline has already passed, the way
 * mik__http_start_native would minus the background task. Ownership of
 * `conn` transfers to the entry; mik__pending_drop frees it. */
static uint32_t seed_expired_native_pending() {
    native_done_calls = 0;
    native_done_status = -1;
    native_done_error[0] = '\0';

    MIKHttpState* state = mik__http(rt);
    MIKHttpPending p = {};
    p.id = state->next_id++;
    p.conn = new MIKHttpConn;
    p.sink.done = native_sink_done;
    p.deadline_us = 1; /* in the past for any running device */
    state->pending[state->pending_count++] = p;
    return p.id;
}

TEST_CASE("a timed-out native request stays tagged native", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id = seed_expired_native_pending();

    mik__http_consume(ctx);
    int callsAfterTimeout = native_done_calls;
    int statusAfterTimeout = native_done_status;
    char errorAfterTimeout[64];
    snprintf(errorAfterTimeout, sizeof(errorAfterTimeout), "%s", native_done_error);
    size_t countAfterTimeout = mik__http(rt)->pending_count;
    /* The entry outlives the timeout waiting for the task's terminal message.
     * sink.done is what marks it native; clearing it would send that message
     * into the JS branch and onto promises this entry never created. */
    bool stillTaggedNative = mik__http(rt)->pending[0].sink.done != nullptr;

    push_error(id, "connection closed");
    mik__http_consume(ctx);
    int callsAfterTerminal = native_done_calls;
    size_t countAfterTerminal = mik__http(rt)->pending_count;

    teardown();

    TEST_ASSERT_EQUAL_MESSAGE(1, callsAfterTimeout, "deadline sweep reports once");
    TEST_ASSERT_EQUAL(0, statusAfterTimeout);
    TEST_ASSERT_EQUAL_STRING("timeout", errorAfterTimeout);
    TEST_ASSERT_EQUAL_MESSAGE(1, countAfterTimeout, "entry waits for the terminal message");
    TEST_ASSERT_TRUE_MESSAGE(stillTaggedNative, "sink.done survives the timeout");
    TEST_ASSERT_EQUAL_MESSAGE(1, callsAfterTerminal, "done is terminal, not repeated");
    TEST_ASSERT_EQUAL_MESSAGE(0, countAfterTerminal, "terminal message drops the entry");
}

TEST_CASE("destroy skips promises on a timed-out native request", "[http]") {
    setup();
    ensure_http_initialized();

    uint32_t id = seed_expired_native_pending();
    mik__http_consume(ctx);

    /* Leave the entry in place and let destroy drain the terminal message.
     * It must take the native branch and free no promises: a native entry's
     * headers_promise was never built. */
    push_error(id, "connection closed");
    int callsBeforeTeardown = native_done_calls;

    teardown();

    TEST_ASSERT_EQUAL(1, callsBeforeTeardown);
}

/* A loopback listener that accepts and never answers parks a real worker in
 * fetch_headers, where only shutdown() wakes it before the 10 s socket timeout. */
TEST_CASE("cancel wakes a native request blocked on the socket", "[http]") {
    setup();
    ensure_http_initialized();
    native_done_calls = 0;

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addr_len = sizeof(addr);
    bool listening = listener >= 0 &&
                     bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                     listen(listener, 1) == 0 &&
                     getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0;

    char url[48];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", ntohs(addr.sin_port));
    MIKHttpNativeRequest req = {};
    req.url = url;
    req.method = "GET";
    MIKHttpNativeSink sink = {};
    sink.done = native_sink_done;
    uint32_t id = listening ? mik__http_start_native(rt, &req, &sink) : 0;

    /* Wait for the request bytes: the worker has then written and moves on to
     * fetch_headers. The delay lets it get past its last cancel check. */
    int server = -1;
    bool gotRequest = false;
    if (id) {
        timeval tv = {5, 0};
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listener, &fds);
        if (select(listener + 1, &fds, nullptr, nullptr, &tv) == 1) {
            server = accept(listener, nullptr, nullptr);
        }
        if (server >= 0) {
            setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            char buf[64];
            gotRequest = recv(server, buf, sizeof(buf), 0) > 0;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    int64_t start_us = esp_timer_get_time();
    if (id) mik__http_cancel_native(rt, id);
    while (mik__http(rt)->pending_count > 0 && esp_timer_get_time() - start_us < 5000000) {
        mik__http_consume(ctx);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    size_t pendingCount = mik__http(rt)->pending_count;
    int doneCalls = native_done_calls;

    if (server >= 0) close(server);
    if (listener >= 0) close(listener);
    teardown();

    TEST_ASSERT_TRUE_MESSAGE(listening, "loopback listener");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, id, "request started");
    TEST_ASSERT_TRUE_MESSAGE(gotRequest, "worker sent its request");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "worker ended long before the socket timeout");
    TEST_ASSERT_EQUAL_MESSAGE(0, doneCalls, "a cancelled native request never calls back");
}

TEST_CASE("the http module slot is stable across runtimes", "[http]") {
    setup();
    ensure_http_initialized();
    int slotInFirstRuntime = mik__http_slot;
    teardown();

    /* A second runtime must find http at the same index, and no other module
     * may be handed that index here. */
    setup();
    int burned = MIK_ReserveModuleSlot();
    ensure_http_initialized();
    int slotInSecondRuntime = mik__http_slot;
    MIKHttpState* state = mik__http(rt);
    size_t pendingCount = state ? state->pending_count : 999;
    teardown();

    TEST_ASSERT_EQUAL_MESSAGE(slotInFirstRuntime, slotInSecondRuntime,
                              "the same module keeps the same slot");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(burned, slotInSecondRuntime,
                                  "http must not share a slot with another module");
    TEST_ASSERT_EQUAL_MESSAGE(0, pendingCount, "fresh state, not another module's bytes");
}
