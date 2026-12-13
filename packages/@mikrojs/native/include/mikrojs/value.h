/* Scope-bound ownership for QuickJS values. Header-only, no heap, no
 * exceptions: compiles down to the JS_FreeValue written by hand otherwise. */
#pragma once

#include <quickjs.h>

/* Owns one reference to a JSValue. No implicit conversion, because JSValueConst
 * is JSValue: get() borrows, release() hands the reference to a consuming API. */
class MIKValue {
   public:
    MIKValue(JSContext* ctx, JSValue v) : ctx_(ctx), v_(v) {}
    /* Always inlined: out of line, GCC -Os keeps each owner in a stack slot for `this`. */
    [[gnu::always_inline]] ~MIKValue() { JS_FreeValue(ctx_, v_); }

    MIKValue(MIKValue&&) = delete;
    MIKValue(const MIKValue&) = delete;
    MIKValue& operator=(const MIKValue&) = delete;

    JSValueConst get() const { return v_; }
    [[nodiscard]] JSValue release() {
        JSValue v = v_;
        v_ = JS_UNDEFINED;
        return v;
    }

   private:
    JSContext* ctx_;
    JSValue v_;
};
