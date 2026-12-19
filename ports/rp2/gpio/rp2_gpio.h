/* mikro/gpio hooks for the rest of the RP2 port (mik_gpio_rp2.cpp). */
#pragma once

#include <quickjs.h>

/* After light sleep: makes every onChange recheck its pin, since edges during
 * the sleep may have been lost. */
void mik__gpio_rp2_wake_done(void);

/* Returns the InvalidGpio Result unless `gpio` is a chip pin, else
 * JS_UNDEFINED. The Pico 2 W's LED gets its own message. */
JSValue mik__gpio_rp2_check(JSContext* ctx, int gpio);
