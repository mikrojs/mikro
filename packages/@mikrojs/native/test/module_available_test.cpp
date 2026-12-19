#include <cstring>
#include <string>

#include <mikrojs/mikrojs.h>
#include <mikrojs/private.h>
#include <quickjs.h>

#include <doctest.h>

/* mikro/module's available(): whether the firmware can load a module, checked
 * without loading it. The host library has none of the device native modules
 * (native:mikro/sleep, native:mikro/wifi, native:mikro/ble, ...). */

namespace {

/* `available(spec)` for each spec, as "spec=true,spec=false,…". */
std::string check(MIKRuntime* rt, const char* specs) {
    JSContext* ctx = MIK_GetJSContext(rt);
    std::string code = std::string("import {available} from 'mikro/module'\n") +
                       "globalThis.__r = [" + specs +
                       "].map((s) => `${s}=${available(s)}`).join(',')\n";
    JSValue ret = MIK_EvalModuleContent(ctx, "/app/main.js", code.c_str(), code.size());
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, exc);
        FAIL_CHECK("eval threw: " << (s ? s : ""));
        if (s) JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, exc);
        return "";
    }
    JS_FreeValue(ctx, ret);
    MIK_Loop(rt);
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue r = JS_GetPropertyStr(ctx, global, "__r");
    const char* s = JS_ToCString(ctx, r);
    std::string out = s ? s : "";
    if (s) JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, global);
    return out;
}

int s_init_calls = 0;

int pkg_module_init(JSContext* ctx, JSModuleDef* m) {
    return JS_SetModuleExport(ctx, m, "answer", JS_NewInt32(ctx, 42));
}

JSModuleDef* pkg_init(JSContext* ctx) {
    s_init_calls++;
    JSModuleDef* m = JS_NewCModule(ctx, "@acme/sensor", pkg_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "answer");
    return m;
}

}  // namespace

TEST_CASE("available: builtins in the table and C modules" *
          doctest::test_suite("modules")) {
    auto* rt = MIK_NewRuntime();
    CHECK(check(rt, "'mikro/fs', 'mikro/module', 'mikro/cbor', 'mikro/inspect'") ==
          "mikro/fs=true,mikro/module=true,mikro/cbor=true,mikro/inspect=true");
    MIK_FreeRuntime(rt);
}

TEST_CASE("available: false for modules this build lacks" * doctest::test_suite("modules")) {
    auto* rt = MIK_NewRuntime();
    /* mikro/sleep (bytecode) and mikro/wifi (C) are in the host build, but the
     * native modules they import are not. mikro/gpio is device-only. */
    CHECK(check(rt, "'mikro/sleep', 'mikro/wifi', 'mikro/gpio', 'mikro/nope', 'mikro'") ==
          "mikro/sleep=false,mikro/wifi=false,mikro/gpio=false,mikro/nope=false,mikro=false");
    MIK_FreeRuntime(rt);
}

TEST_CASE("available: false for native: names, paths and unknown packages" *
          doctest::test_suite("modules")) {
    auto* rt = MIK_NewRuntime();
    CHECK(check(rt, "'native:mikro/sys', 'native:mikro/sleep', './util.js', '/lib/x.js', "
                    "'@acme/js-only', ''") ==
          "native:mikro/sys=false,native:mikro/sleep=false,./util.js=false,/lib/x.js=false,"
          "@acme/js-only=false,=false");
    MIK_FreeRuntime(rt);
}

TEST_CASE("available: a virtual module provides the native a builtin imports" *
          doctest::test_suite("modules")) {
    auto* rt = MIK_NewRuntime();
    static const char kStub[] = "export {}\n";
    MIK_RegisterVirtualModule(rt, "native:mikro/sleep", kStub, strlen(kStub));
    MIK_RegisterVirtualModule(rt, "native:mikro/wifi", kStub, strlen(kStub));
    CHECK(check(rt, "'mikro/sleep', 'mikro/wifi', 'mikro/ble'") ==
          "mikro/sleep=true,mikro/wifi=true,mikro/ble=false");
    MIK_FreeRuntime(rt);
}

TEST_CASE("available: mikro/ota/client needs HTTP, mikro/ota does not" *
          doctest::test_suite("modules")) {
    auto* rt = MIK_NewRuntime();
    static const char kStub[] = "export {}\n";
    /* A build without a network stack still registers the OTA client. */
    MIK_RegisterVirtualModule(rt, "native:mikro/ota_client", kStub, strlen(kStub));
    CHECK(check(rt, "'mikro/ota', 'mikro/ota/client'") ==
          "mikro/ota=true,mikro/ota/client=false");
    MIK_RegisterVirtualModule(rt, "native:mikro/http", kStub, strlen(kStub));
    CHECK(check(rt, "'mikro/ota', 'mikro/ota/client'") ==
          "mikro/ota=true,mikro/ota/client=true");
    MIK_FreeRuntime(rt);
}

TEST_CASE("available: a package's native module, without loading it" *
          doctest::test_suite("modules")) {
    mik_module_desc_t desc = {"@acme/sensor", pkg_init, nullptr, nullptr,
                              mik__module_registry_head};
    mik__module_registry_head = &desc;
    s_init_calls = 0;

    auto* rt = MIK_NewRuntime();
    CHECK(check(rt, "'@acme/sensor', '@acme/sensor/other'") ==
          "@acme/sensor=true,@acme/sensor/other=false");
    CHECK_EQ(0, s_init_calls);
    MIK_FreeRuntime(rt);
    mik__module_registry_head = desc.next;
}
