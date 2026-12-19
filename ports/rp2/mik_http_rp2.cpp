/* native:mikro/http, reduced to what mikro/test imports: it counts requests
 * still in flight after a test file. There is no HTTP on this port yet, so
 * the count is always zero. */

#include "mikrojs/mikrojs.h"

static JSValue mik__http_pending_count(JSContext* ctx, JSValue this_val, int argc, JSValue* argv) {
    return JS_NewInt32(ctx, 0);
}

static int mik__http_module_init(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "pendingCount",
                       JS_NewCFunction(ctx, mik__http_pending_count, "pendingCount", 0));
    return 0;
}

static JSModuleDef* mik__http_init(JSContext* ctx) {
    JSModuleDef* m = JS_NewCModule(ctx, "native:mikro/http", mik__http_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "pendingCount");
    return m;
}

MIK_REGISTER_MODULE(http, "native:mikro/http", mik__http_init, nullptr, nullptr)
