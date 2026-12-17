/* mikro/ota and mikro/ota/client driven from JS, against a directory, an
 * in-memory store and a stand-in HTTP transport (ota_stubs.cpp). Covers app
 * code that calls back into the module from its own callbacks. */

#include <ftw.h>
#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <mikrojs/device_store.h>
#include <mikrojs/http_native.h>
#include <mikrojs/mikrojs.h>
#include <mikrojs/private.h>
/* utils.h has its own CHECK macros; drop them so doctest's win without warnings. */
#include <mikrojs/utils.h>
#undef CHECK
#undef CHECK_EQ
#undef CHECK_GE
#undef CHECK_GT
#undef CHECK_LE
#undef CHECK_LT
#undef CHECK_NE

#include <doctest.h>

#include "ota_stubs.h"
#include "temp_dir.h"

namespace {

int rm_cb(const char* path, const struct stat*, int, struct FTW*) { return remove(path); }

std::map<std::string, std::vector<uint8_t>> s_kv;
std::map<std::string, std::string> s_state;

std::vector<uint8_t> cbor_text(const char* s) {
    std::vector<uint8_t> out;
    size_t n = strlen(s);
    out.push_back(static_cast<uint8_t>(0x60 | n));
    out.insert(out.end(), s, s + n);
    return out;
}

MIKOtaKvStatus kv_get(const char* ns, const char* key, uint8_t* out, size_t* len) {
    auto it = s_kv.find(std::string(ns) + "/" + key);
    if (it == s_kv.end()) return MIK_OTA_KV_ABSENT;
    if (out) {
        if (*len < it->second.size()) return MIK_OTA_KV_ERROR;
        memcpy(out, it->second.data(), it->second.size());
    }
    *len = it->second.size();
    return MIK_OTA_KV_OK;
}
bool kv_set(const char* ns, const char* key, const uint8_t* blob, size_t len) {
    s_kv[std::string(ns) + "/" + key].assign(blob, blob + len);
    return true;
}
int kv_delete(const char* ns, const char* key) {
    return s_kv.erase(std::string(ns) + "/" + key) ? 1 : 0;
}

void* state_open(bool) {
    return &s_state;
}
void state_close(void*) {}
bool state_commit(void*) {
    return true;
}
bool state_get_u8(void*, const char* key, uint8_t* out) {
    auto it = s_state.find(key);
    if (it == s_state.end()) return false;
    *out = static_cast<uint8_t>(strtoul(it->second.c_str(), nullptr, 10));
    return true;
}
bool state_set_u8(void*, const char* key, uint8_t value) {
    s_state[key] = std::to_string(value);
    return true;
}
bool state_get_u32(void*, const char* key, uint32_t* out) {
    auto it = s_state.find(key);
    if (it == s_state.end()) return false;
    *out = static_cast<uint32_t>(strtoul(it->second.c_str(), nullptr, 10));
    return true;
}
bool state_set_u32(void*, const char* key, uint32_t value) {
    s_state[key] = std::to_string(value);
    return true;
}
bool state_get_str(void*, const char* key, char* out, size_t cap) {
    auto it = s_state.find(key);
    if (it == s_state.end() || it->second.empty() || it->second.size() + 1 > cap) return false;
    memcpy(out, it->second.c_str(), it->second.size() + 1);
    return true;
}
bool state_set_str(void*, const char* key, const char* value) {
    s_state[key] = value;
    return true;
}
void state_erase(void*, const char* key) {
    s_state.erase(key);
}

/* A check-in answered 200 with {config: {version: '1.0.0', rev: 'r1', doc: {a: 1}}}. */
uint32_t answer_with_config(const MIKHttpNativeSink* sink) {
    static const uint8_t body[] = {
        0xA1, 0x66, 'c', 'o', 'n', 'f', 'i', 'g', 0xA3, 0x67, 'v', 'e', 'r', 's', 'i', 'o',
        'n',  0x65, '1', '.', '0', '.', '0', 0x63, 'r', 'e', 'v', 0x62, 'r', '1', 0x63,
        'd',  'o',  'c', 0xA1, 0x61, 'a', 0x01};
    static uint32_t id = 0;
    sink->headers(sink->user_data, 200);
    sink->data(sink->user_data, body, sizeof(body));
    sink->done(sink->user_data, 200, nullptr);
    return ++id;
}

/* 64 hex digits, the length of a SHA-256 */
constexpr char kChecksum[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

struct OtaModuleFixture {
    std::string root;
    MIKDeviceStore store = {};

    OtaModuleFixture() {
        root = mik_test_temp_dir("mik_ota_module");
        s_kv.clear();
        s_state.clear();
        s_kv["mik.sys/ota.registry"] = cbor_text("https://r.example");
        s_kv["mik.sys/ota.updateKey"] = cbor_text("key");
        g_ota_stub_install_ok = true;
        g_ota_stub_installs = 0;
        g_ota_stub_sha = kChecksum;
        g_ota_stub_http = nullptr;
        write_file("/package.json", R"({"name":"x","version":"1.0.0"})");
        write_file("/mikro.app.json", R"({"configDefaults":{"a":0}})");

        store.fs_base = root.c_str();
        store.kv_get = kv_get;
        store.kv_set = kv_set;
        store.kv_delete = kv_delete;
        store.state_open = state_open;
        store.state_close = state_close;
        store.state_commit = state_commit;
        store.state_get_u8 = state_get_u8;
        store.state_set_u8 = state_set_u8;
        store.state_get_u32 = state_get_u32;
        store.state_set_u32 = state_set_u32;
        store.state_get_str = state_get_str;
        store.state_set_str = state_set_str;
        store.state_erase = state_erase;
        MIK_SetDeviceStore(&store);
    }

    ~OtaModuleFixture() {
        g_ota_stub_http = nullptr;
        g_ota_stub_sha = nullptr;
        MIK_SetDeviceStore(nullptr);
        nftw(root.c_str(), rm_cb, 8, FTW_DEPTH | FTW_PHYS);
    }

    void write_file(const char* rel, const char* text) const {
        FILE* f = fopen((root + rel).c_str(), "w");
        REQUIRE(f != nullptr);
        fputs(text, f);
        fclose(f);
    }

    /* One boot: evaluate `code` as the main module, run the loop a few turns,
     * and return globalThis.out as a string. */
    std::string boot(const char* code) const {
        MIKRuntime* rt = MIK_NewRuntime();
        REQUIRE(rt != nullptr);
        MIK_SetFSBasePath(rt, root.c_str());
        JSContext* ctx = MIK_GetJSContext(rt);
        JSValue rv = JS_Eval(ctx, code, strlen(code), "main.js", JS_EVAL_TYPE_MODULE);
        if (JS_IsException(rv)) mik_dump_error(ctx);
        CHECK_FALSE(JS_IsException(rv));
        JS_FreeValue(ctx, rv);
        for (int i = 0; i < 20; i++) MIK_Loop(rt);

        JSValue global = JS_GetGlobalObject(ctx);
        JSValue out = JS_GetPropertyStr(ctx, global, "out");
        const char* s = JS_ToCString(ctx, out);
        std::string result = s ? s : "";
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, out);
        JS_FreeValue(ctx, global);
        MIK_FreeRuntime(rt);
        return result;
    }
};

}  // namespace

TEST_SUITE("ota: module") {

/* watch() from beforeCheck used to replace the hooks object while its own
 * call was still running: a use-after-free. */
TEST_CASE_FIXTURE(OtaModuleFixture, "watch() is refused inside beforeCheck") {
    std::string out = boot(
        "import {watch} from 'mikro/ota/client'\n"
        "const w = watch({initialDelayMs: 0, jitter: false, beforeCheck: () => {\n"
        "  w.stop()\n"
        "  try { watch({beforeCheck() {}}); globalThis.out = 'accepted' }\n"
        "  catch (e) { globalThis.out = e instanceof TypeError ? 'refused' : String(e) }\n"
        "}}).value\n");
    CHECK(out == "refused");
}

/* watch() from onConfig used to free onConfig and the round callback while
 * they ran: a use-after-free. */
TEST_CASE_FIXTURE(OtaModuleFixture, "watch() is refused inside onConfig") {
    g_ota_stub_http = answer_with_config;
    std::string out = boot(
        "import {watch} from 'mikro/ota/client'\n"
        "const w = watch({initialDelayMs: 0, jitter: false, onConfig: (c) => {\n"
        "  w.stop()\n"
        "  try { watch({onConfig() {}}); globalThis.out = 'accepted' }\n"
        "  catch (e) { globalThis.out = (e instanceof TypeError ? 'refused ' : '') + c.a }\n"
        "}}).value\n");
    CHECK(out == "refused 1");
}

/* onResult hands over what check() would have returned, before onConfig. */
TEST_CASE_FIXTURE(OtaModuleFixture, "watch() reports each round to onResult") {
    g_ota_stub_http = answer_with_config;
    std::string out = boot(
        "import {watch} from 'mikro/ota/client'\n"
        "globalThis.out = ''\n"
        "const w = watch({initialDelayMs: 0, jitter: false,\n"
        "  onResult: (r) => { w.stop(); globalThis.out += r.status + ' ' + r.configUpdated },\n"
        "  onConfig: (c) => { globalThis.out += ' config ' + c.a },\n"
        "}).value\n");
    CHECK(out == "up-to-date true config 1");
}

/* The case onResult exists for: a failing round is otherwise invisible to the app. */
TEST_CASE_FIXTURE(OtaModuleFixture, "watch() reports a failed round to onResult") {
    std::string out = boot(
        "import {watch} from 'mikro/ota/client'\n"
        "const w = watch({initialDelayMs: 0, jitter: false, onResult: (r) => {\n"
        "  w.stop()\n"
        "  globalThis.out = r.status + ' ' + r.error.name\n"
        "}}).value\n");
    CHECK(out == "failed Network");
}

TEST_CASE_FIXTURE(OtaModuleFixture, "watch() is refused inside onResult") {
    std::string out = boot(
        "import {watch} from 'mikro/ota/client'\n"
        "const w = watch({initialDelayMs: 0, jitter: false, onResult: () => {\n"
        "  w.stop()\n"
        "  try { watch({onResult() {}}); globalThis.out = 'accepted' }\n"
        "  catch (e) { globalThis.out = e instanceof TypeError ? 'refused' : String(e) }\n"
        "}}).value\n");
    CHECK(out == "refused");
}

/* What the refusal's message suggests: restart once the round has ended. */
TEST_CASE_FIXTURE(OtaModuleFixture, "watch() deferred from onConfig with setTimeout is accepted") {
    g_ota_stub_http = answer_with_config;
    std::string out = boot(
        "import {watch} from 'mikro/ota/client'\n"
        "const w = watch({initialDelayMs: 0, jitter: false, onConfig: () => {\n"
        "  setTimeout(() => {\n"
        "    w.stop()\n"
        "    globalThis.out = String(watch({initialDelayMs: 1e9}).ok)\n"
        "  }, 0)\n"
        "}}).value\n");
    CHECK(out == "true");
}

/* The own-transport flow: settle() stages a document with the offered
 * release; after the install, ota.reconcile() must promote it the way the
 * built-in client does, or config() keeps the old document. */
TEST_CASE_FIXTURE(OtaModuleFixture, "reconcile() promotes the config staged with a release") {
    boot("import {ota} from 'mikro/ota'\n"
         "ota.settle({config: {version: '2.0.0', rev: 'r2', doc: {a: 42}}})\n");
    CHECK(s_kv.count("mik.sys/ota.cfgNext") == 1);

    /* What the boot reconcile leaves after installing the offered build. */
    write_file("/package.json", R"({"name":"x","version":"2.0.0"})");
    s_state["oInst"] = kChecksum;

    std::string after = boot(
        "import {ota} from 'mikro/ota'\n"
        "ota.reconcile()\n"
        "globalThis.out = ota.config().a + ' ' + ota.report().configRev\n");
    CHECK(after == "42 r2");
    CHECK(s_kv.count("mik.sys/ota.cfgNext") == 0);
}

/* finish() is on the object the download callback gets; applyOffer used to
 * finish a second time and report a staged build as InstallFailed. */
TEST_CASE_FIXTURE(OtaModuleFixture, "finish() inside the download callback stages once") {
    std::string out = boot(
        "import {ota} from 'mikro/ota'\n"
        "const offer = {url: 'https://x.example/b.tgz', checksum: 'a'.repeat(64), size: 3}\n"
        "ota.applyOffer(offer, async (u) => {\n"
        "  u.write(new Uint8Array([1, 2, 3]))\n"
        "  globalThis.finished = u.finish().ok\n"
        "  return {ok: true}\n"
        "}).then((r) => {\n"
        "  globalThis.out = globalThis.finished + ' ' + (r.ok ? r.value : r.error.name)\n"
        "})\n");
    CHECK(out == "true staged");
}

}  // TEST_SUITE
