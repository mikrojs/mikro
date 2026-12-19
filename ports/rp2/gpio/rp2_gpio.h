/* mikro/gpio hooks for the rest of the RP2 port (mik_gpio_rp2.cpp). */
#pragma once

/* After light sleep: makes every onChange recheck its pin, since edges during
 * the sleep may have been lost. */
void mik__gpio_rp2_wake_done(void);
