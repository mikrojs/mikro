#include <ftw.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <string>

#include <mikrojs/mikrojs.h>
#include <quickjs.h>

#include <doctest.h>

#include "temp_dir.h"

/* A throwing getter, a failed conversion or a wrong argument type must either
 * throw or be drained: an exception left pending behind a normal return
 * surfaces later as an uncaught error and stops the app. */

namespace {

int rm_cb(const char* path, const struct stat*, int, struct FTW*) { return remove(path); }

struct Fixture {
    std::string root;
    MIKRuntime* rt = nullptr;
    JSContext* ctx = nullptr;

    Fixture() {
        root = mik_test_temp_dir("mik_pending_exc");
        rt = MIK_NewRuntime();
        REQUIRE(rt != nullptr);
        MIK_SetFSRoot(rt, root.c_str());
        ctx = MIK_GetJSContext(rt);
    }

    ~Fixture() {
        MIK_FreeRuntime(rt);
        nftw(root.c_str(), rm_cb, 8, FTW_DEPTH | FTW_PHYS);
    }

    /* Runs `body` as a module (it sets globalThis.out) and returns out. */
    std::string run(const std::string& body) {
        std::string code =
            "import {from} from 'mikro/observable'\n"
            "import {inspect} from 'mikro/inspect'\n"
            "import {encode} from 'mikro/cbor'\n"
            "import * as fs from 'mikro/fs'\n"
            "import {assert} from 'mikro/test'\n"
            "import {prepareBody} from 'mikro/http/helpers'\n" +
            body;
        JSValue rv = JS_Eval(ctx, code.c_str(), code.size(), "mikro/test-pending-driver",
                             JS_EVAL_TYPE_MODULE);
        REQUIRE_FALSE(JS_IsException(rv));
        CHECK_EQ(JS_PromiseState(ctx, rv), JS_PROMISE_FULFILLED);
        JS_FreeValue(ctx, rv);
        CHECK_FALSE(JS_HasException(ctx));

        JSValue g = JS_GetGlobalObject(ctx);
        JSValue v = JS_GetPropertyStr(ctx, g, "out");
        const char* s = JS_ToCString(ctx, v);
        std::string out = s ? s : "";
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, g);
        return out;
    }
};

/* "no throw", or the message of what was thrown. */
const char* CATCH = "const attempt = (fn) => { try { fn(); return 'no throw' } catch (e) {"
                    " return e.message } }\n";

}  // namespace

TEST_CASE_FIXTURE(Fixture, "a throwing then or observer getter throws from from()/subscribe()" *
                               doctest::test_suite("pending_exception")) {
    CHECK_EQ(run(std::string(CATCH) +
                 "globalThis.out = attempt(() => from({get then() { throw new Error('t') }}))"),
             "t");
    CHECK_EQ(run(std::string(CATCH) +
                 "globalThis.out = attempt(() =>"
                 "  from([1]).subscribe({get next() { throw new Error('n') }}))"),
             "n");
}

TEST_CASE_FIXTURE(Fixture, "inspect drains failed iterator reads and string conversions" *
                               doctest::test_suite("pending_exception")) {
    std::string out = run(
        "const m = new Map([[1, 2]])\n"
        "m.entries = () => ({next() { return {get done() { throw new Error('d') }} }})\n"
        "const f = function () {}\n"
        "Object.defineProperty(f, 'name', {value: Symbol('s')})\n"
        "const e = new Error('m')\n"
        "e.name = Symbol('x')\n"
        "globalThis.out = [inspect(m), inspect(f), inspect(e).split('\\n')[0]].join('|')");
    CHECK(out.find("Map{") == 0);
}

TEST_CASE_FIXTURE(Fixture, "cbor encode throws what a getter threw and rejects a detached buffer" *
                               doctest::test_suite("pending_exception")) {
    CHECK_EQ(run(std::string(CATCH) +
                 "globalThis.out = attempt(() => encode({get x() { throw new Error('g') }}))"),
             "g");
    std::string out = run(
        "const u = new Uint8Array(4)\n"
        "u.buffer.transfer()\n"
        "try { encode(u); globalThis.out = 'no throw' } catch (e) { globalThis.out = e.name }");
    CHECK_EQ(out, "TypeError");
}

TEST_CASE_FIXTURE(Fixture, "fs options that throw stop writeFile and mkdir" *
                               doctest::test_suite("pending_exception")) {
    CHECK_EQ(run(std::string(CATCH) +
                 "globalThis.out = attempt(() =>"
                 "  fs.writeFile('/x.txt', 'hi', {get create() { throw new Error('c') }}))"),
             "c");
    CHECK_EQ(run(std::string(CATCH) +
                 "globalThis.out = attempt(() =>"
                 "  fs.mkdir('/d', {get recursive() { throw new Error('r') }}))"),
             "r");
    struct stat st;
    CHECK(stat((root + "/x.txt").c_str(), &st) != 0);
    CHECK(stat((root + "/d").c_str(), &st) != 0);
}

TEST_CASE_FIXTURE(Fixture, "assert survives a replaced Error and throwing Result fields" *
                               doctest::test_suite("pending_exception")) {
    std::string out = run(
        "const E = Error\n"
        "globalThis.Error = function () { throw new E('replaced') }\n"
        "let name\n"
        "try { assert.equal(1, 2) } catch (e) { name = e.name + ':' + (e instanceof E) }\n"
        "globalThis.Error = E\n"
        "globalThis.out = name");
    CHECK_EQ(out, "AssertError:true");
    CHECK_EQ(run(std::string(CATCH) +
                 "globalThis.out = attempt(() =>"
                 "  assert.ok({ok: false, get error() { throw new Error('e') }}))"),
             "e");
}

TEST_CASE_FIXTURE(Fixture, "a request body that is not bytes or a string throws" *
                               doctest::test_suite("pending_exception")) {
    std::string out = run(
        "try { prepareBody({body: new ArrayBuffer(4)}); globalThis.out = 'no throw' }"
        " catch (e) { globalThis.out = e.name }");
    CHECK_EQ(out, "TypeError");
}

TEST_CASE_FIXTURE(Fixture, "env rebuild does not call the app's Object.freeze" *
                               doctest::test_suite("pending_exception")) {
    const char* code = "Object.freeze = () => { throw new Error('f') }";
    JSValue rv = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_GLOBAL);
    REQUIRE_FALSE(JS_IsException(rv));
    JS_FreeValue(ctx, rv);
    MIK_SetEnvVar(rt, "A", "1");
    MIK_RebuildEnv(rt);
    CHECK_FALSE(JS_HasException(ctx));
}
