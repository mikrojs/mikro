/* The CYW43439 wireless chip on the Pico 2 W. It starts on first use by a
 * native module, from the JS task, and powers off when its last user lets go. */
#pragma once

enum {
    MIK_RP2_CYW43_LED = 1 << 0,
    MIK_RP2_CYW43_WIFI = 1 << 1, /* also starts lwIP */
    MIK_RP2_CYW43_BLE = 1 << 2,
};

/* Starts the driver task, powers the chip up and loads its firmware. Returns 0
 * or a PICO_ERROR_* code; never panics. Call with the scheduler running and
 * without holding the cyw43 lock. */
int mik__rp2_cyw43_ensure(int user);

/* Drops `user`; the chip powers off when no user is left. */
void mik__rp2_cyw43_release(int user);

/* Powers the chip off whoever uses it, before deep sleep. */
void mik__rp2_cyw43_power_off(void);

/* True once WiFi has started lwIP. lwIP then stays up until the next reset,
 * so sockets keep working (without a route) after the chip powers off. */
bool mik__rp2_cyw43_lwip_up(void);

/* Short text for a PICO_ERROR_* code returned by the driver, followed by the
 * driver's last log line since mik__rp2_cyw43_clear_reason() when it printed one. */
const char* mik__rp2_cyw43_strerror(int err);

/* Forgets the last log line. Any printf counts, not only the driver's, so call
 * it right before the driver call whose error is reported. */
void mik__rp2_cyw43_clear_reason(void);
