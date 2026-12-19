#include "rp2_identity.h"

#include <cstdint>
#include <cstring>

#include "hardware/structs/watchdog.h"
#include "hardware/watchdog.h"
#include "mikrojs/platform.h"
#include "nanocbor/nanocbor.h"
#include "pico/unique_id.h"
#include "rp2_kv.h"
#if !PICO_RP2040
#include "hardware/structs/powman.h"
#endif

/* Same scheme as the ESP32 id: the value right-aligned, 5 bits per char from
 * the most significant end. 64 bits take 13 chars; the first carries 4 bits. */
static void mik__rp2_cb32_u64(uint64_t v, char out[14]) {
    static const char cb32[] = "0123456789abcdefghjkmnpqrstvwxyz";
    for (int i = 12; i >= 0; i--) {
        out[i] = cb32[v & 0x1f];
        v >>= 5;
    }
    out[13] = '\0';
}

const char* mik__rp2_get_device_id(void) {
    static_assert(PICO_UNIQUE_BOARD_ID_SIZE_BYTES == 8);
    static char id[14] = {0};
    if (id[0] == '\0') {
        /* id[0] is the most significant byte, as in the USB serial string. */
        pico_unique_board_id_t uid;
        pico_get_unique_board_id(&uid);
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) {
            v = (v << 8) | uid.id[i];
        }
        mik__rp2_cb32_u64(v, id);
    }
    return id;
}

/* Stored as a CBOR text string, the format ESP32 keeps in NVS and CMD_KV_SET
 * writes, so either path reads the other's value. */
static char mik__rp2_device_name[128] = {0};

const char* mik__rp2_get_device_name(void) {
    uint8_t buf[256];
    int len = mik__rp2_kv_get("mik.sys", "name", buf, sizeof(buf));
    if (len <= 0 || (size_t)len > sizeof(buf)) return NULL;

    nanocbor_value_t decoder;
    nanocbor_decoder_init(&decoder, buf, (size_t)len);
    const uint8_t* str = NULL;
    size_t str_len = 0;
    if (nanocbor_get_tstr(&decoder, &str, &str_len) < 0) return NULL;
    if (str_len == 0 || str_len >= sizeof(mik__rp2_device_name)) return NULL;

    memcpy(mik__rp2_device_name, str, str_len);
    mik__rp2_device_name[str_len] = '\0';
    return mik__rp2_device_name;
}

void mik__rp2_set_device_name(const char* value) {
    if (!value || value[0] == '\0') {
        mik__rp2_kv_delete("mik.sys", "name");
        return;
    }
    uint8_t buf[256];
    nanocbor_encoder_t enc;
    nanocbor_encoder_init(&enc, buf, sizeof(buf));
    if (nanocbor_put_tstrn(&enc, value, strlen(value)) < 0) return;
    mik__rp2_kv_set("mik.sys", "name", buf, nanocbor_encoded_len(&enc));
}

static const char* mik__rp2_read_reset_reason(void) {
    /* The watchdog comes first: its reset leaves chip_reset at the last
     * chip-level cause, while a chip-level reset clears the watchdog reason. */
    if (watchdog_enable_caused_reboot()) return MIK_RESET_WATCHDOG;
    /* watchdog_reboot(), which restart() uses, and the bootrom's reboot. */
    if (watchdog_hw->reason) return "software";
#if PICO_RP2040
    return "power-on";
#else
    uint32_t r = powman_hw->chip_reset;
    if (r & POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS) return "power-glitch";
    if (r & (POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_RSM_BITS |
             POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_SWCORE_BITS |
             POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_BITS |
             POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_ASYNC_BITS)) {
        return MIK_RESET_WATCHDOG;
    }
    if (r & (POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS | POWMAN_CHIP_RESET_HAD_RESCUE_BITS |
             POWMAN_CHIP_RESET_HAD_HZD_SYS_RESET_REQ_BITS)) {
        return "jtag";
    }
    if (r & POWMAN_CHIP_RESET_HAD_SWCORE_PD_BITS) return "deep-sleep";
    if (r & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS) return "external";
    if (r & POWMAN_CHIP_RESET_HAD_BOR_BITS) return MIK_RESET_BROWNOUT;
    /* Last: a power-on clears the others, so it cannot hide one of them. */
    if (r & POWMAN_CHIP_RESET_HAD_POR_BITS) return "power-on";
    return "unknown";
#endif
}

static const char* s_reset_reason = NULL;

const char* mik__rp2_get_reset_reason(void) {
    if (!s_reset_reason) s_reset_reason = mik__rp2_read_reset_reason();
    return s_reset_reason;
}

void mik__rp2_note_app_restart(void) {
    s_reset_reason = "software";
}
