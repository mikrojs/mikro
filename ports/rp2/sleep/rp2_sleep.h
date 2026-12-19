/* Deep and light sleep on the RP2350 (mik_sleep_rp2.cpp), and the always-on
 * timer they share with get_rtc_us. */
#pragma once

#include <cstdint>

/* Runs the always-on timer from the low-power oscillator, which keeps running
 * in deep sleep, and works out what woke the chip. Call once at boot. */
void mik__rp2_rtc_start(void);

/* Microseconds on the always-on timer: keeps counting through deep sleep. */
int64_t mik__rp2_rtc_us(void);

/* Deep sleep with a timer wake, for the platform's deep_sleep_us hook. Returns
 * only when the chip would not sleep. */
void mik__rp2_deep_sleep_us(uint64_t us);

/* "timer", "ext0", "ext1", "gpio", or "undefined" when nothing woke the chip. */
const char* mik__rp2_get_wakeup_cause(void);

/* The app restarted in place, which no sleep caused. */
void mik__rp2_clear_wakeup_cause(void);
