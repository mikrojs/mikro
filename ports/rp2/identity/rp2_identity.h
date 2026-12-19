/* Device identity hooks for MIKPlatform: id, stored name, reset reason. */
#pragma once

/* The 8-byte chip ID as Crockford's Base32: 13 lowercase chars, lossless. */
const char* mik__rp2_get_device_id(void);
/* The name pair under mik.sys/name, a CBOR text string as on ESP32. */
const char* mik__rp2_get_device_name(void);
void mik__rp2_set_device_name(const char* value);
/* Read once, on the first call. */
const char* mik__rp2_get_reset_reason(void);
/* The app restarted in place: report "software" from now on, as ESP32 does
 * after the esp_restart() it uses between sessions. */
void mik__rp2_note_app_restart(void);
