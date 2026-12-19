/* The native HTTP hooks the OTA client links against, on boards without a
 * network stack: native requests never start. native:mikro/http is not
 * registered, so mikro/http/request is not available. */

#include "mikrojs/http_native.h"
#include "mikrojs/mikrojs.h"

bool mik__http_ensure_native(JSContext* ctx) {
    return true;
}

uint32_t mik__http_start_native(MIKRuntime* rt, const MIKHttpNativeRequest* req,
                                const MIKHttpNativeSink* sink) {
    return 0;
}

void mik__http_cancel_native(MIKRuntime* rt, uint32_t id) {}
