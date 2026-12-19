/* CYW43439 bring-up. Nothing runs at boot: the driver task and its stack are
 * heap-allocated on first use, so an app that never touches the chip pays no
 * RAM and no boot delay. lwIP starts only for WiFi, not for the LED.
 * Once created, the task stays: FreeRTOS unlinks a task that deleted itself
 * later, from the idle task, so freeing its TCB here would corrupt the lists. */

#include "rp2_cyw43.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "pico/async_context_freertos.h"
#include "pico/cyw43_arch.h"
#include "pico/cyw43_driver.h"
#include "pico/lwip_freertos.h"
#include "pico/stdio.h"
#include "pico/stdio/driver.h"

extern "C" {
#include "cyw43_internal.h"
#include "cyw43_spi.h"
}

/* The driver task also runs lwIP's receive path (LWIP_TCPIP_CORE_LOCKING_INPUT). */
static constexpr size_t kTaskStackWords = CYW43_TASK_STACK_SIZE;

/* Refuse to start below this. lwIP's tcpip_init panics (LWIP_ASSERT) when it
 * cannot create its thread or mailbox; the driver's own allocations fail cleanly. */
static constexpr size_t kMinFreeHeap = 24 * 1024;

struct MIKCyw43Context {
    async_context_freertos_t ctx;
    StackType_t stack[kTaskStackWords];
};

static MIKCyw43Context* s_ctx = nullptr;
static int s_users = 0;
static bool s_driver_up = false;
/* lwIP binds its core lock to the context and cannot be stopped. */
static bool s_lwip_up = false;

/* GPIO 23, 24, 25 and 29 carry the chip's SPI bus and power enable. Claimed
 * before main() so no app can take them, whether or not it uses the chip. */
static void __attribute__((constructor)) mik__rp2_cyw43_claim_gpios(void) {
    (void)MIK_ClaimGpio(CYW43_DEFAULT_PIN_WL_REG_ON, "cyw43");
    (void)MIK_ClaimGpio(CYW43_DEFAULT_PIN_WL_DATA_OUT, "cyw43");
    (void)MIK_ClaimGpio(CYW43_DEFAULT_PIN_WL_CS, "cyw43");
    (void)MIK_ClaimGpio(CYW43_DEFAULT_PIN_WL_CLOCK, "cyw43");
}

/* The driver says why a bring-up failed only through printf ("no response
 * from CYW43"), which goes to UART0. A second stdio driver keeps its last line
 * so errors can include it. It sees every printf, not only the driver's, so
 * callers clear it right before the call. printf calls are serialised by the SDK. */
static char s_line[64];
static size_t s_line_len = 0;
static char s_reason[64];

static void mik__rp2_cyw43_log_chars(const char* buf, int len) {
    for (int i = 0; i < len; i++) {
        if (buf[i] == '\n') {
            if (s_line_len > 0) {
                memcpy(s_reason, s_line, s_line_len);
                s_reason[s_line_len] = '\0';
                s_line_len = 0;
            }
        } else if (buf[i] != '\r' && s_line_len < sizeof(s_line) - 1) {
            s_line[s_line_len++] = buf[i];
        }
    }
}

static stdio_driver_t s_log_driver = {.out_chars = mik__rp2_cyw43_log_chars};

void mik__rp2_cyw43_clear_reason(void) {
    static bool enabled = false;
    if (!enabled) {
        stdio_set_driver_enabled(&s_log_driver, true);
        enabled = true;
    }
    s_line_len = 0;
    s_reason[0] = '\0';
}

static bool mik__rp2_cyw43_heap_ok(void) {
    return MIK_GetPlatform()->get_free_system_mem() >= kMinFreeHeap;
}

static int mik__rp2_cyw43_start_context(void) {
    if (!mik__rp2_cyw43_heap_ok()) return PICO_ERROR_INSUFFICIENT_RESOURCES;
    s_ctx = static_cast<MIKCyw43Context*>(malloc(sizeof(MIKCyw43Context)));
    if (!s_ctx) return PICO_ERROR_INSUFFICIENT_RESOURCES;
    async_context_freertos_config_t config = async_context_freertos_default_config();
    config.task_priority = CYW43_TASK_PRIORITY;
    config.task_stack_size = kTaskStackWords;
    config.task_stack = s_ctx->stack;
    if (!async_context_freertos_init(&s_ctx->ctx, &config)) {
        free(s_ctx);
        s_ctx = nullptr;
        return PICO_ERROR_INSUFFICIENT_RESOURCES;
    }
    return PICO_OK;
}

static void mik__rp2_cyw43_stop(void) {
    if (s_driver_up) {
        /* Removes the netifs and cuts the chip's power. */
        cyw43_driver_deinit(&s_ctx->ctx.core);
        s_driver_up = false;
    }
}

int mik__rp2_cyw43_ensure(int user) {
    mik__rp2_cyw43_clear_reason();
    if (!s_ctx) {
        int err = mik__rp2_cyw43_start_context();
        if (err != PICO_OK) return err;
    }
    if (!s_driver_up) {
        if (!cyw43_driver_init(&s_ctx->ctx.core)) {
            mik__rp2_cyw43_stop();
            return PICO_ERROR_GENERIC;
        }
        s_driver_up = true;
        /* Any request powers the chip up and loads its firmware; reading
         * WL_GPIO2 (VBUS sense) changes nothing. */
        bool vbus = false;
        int err = cyw43_gpio_get(&cyw43_state, CYW43_WL_GPIO_VBUS_PIN, &vbus);
        if (err != 0) {
            mik__rp2_cyw43_stop();
            /* A failed power-up keeps the SPI bus's PIO state machine and DMA
             * channels, and cyw43_deinit skips a chip that never came up. */
            cyw43_spi_deinit(reinterpret_cast<cyw43_int_t*>(&cyw43_state.cyw43_ll));
            return err;
        }
    }
    if ((user & MIK_RP2_CYW43_WIFI) && !s_lwip_up) {
        if (!mik__rp2_cyw43_heap_ok()) {
            if (s_users == 0) mik__rp2_cyw43_stop();
            return PICO_ERROR_INSUFFICIENT_RESOURCES;
        }
        lwip_freertos_init(&s_ctx->ctx.core);
        s_lwip_up = true;
    }
    s_users |= user;
    mik__rp2_cyw43_clear_reason();
    return PICO_OK;
}

void mik__rp2_cyw43_release(int user) {
    if (!(s_users & user)) return;
    s_users &= ~user;
    if (s_users == 0) mik__rp2_cyw43_stop();
}

void mik__rp2_cyw43_power_off(void) {
    s_users = 0;
    mik__rp2_cyw43_stop();
}

bool mik__rp2_cyw43_lwip_up(void) {
    return s_lwip_up;
}

static const char* mik__rp2_cyw43_error_text(int err) {
    switch (err) {
        case PICO_ERROR_TIMEOUT:
            return "timed out";
        case PICO_ERROR_NOT_PERMITTED:
            return "not permitted";
        case PICO_ERROR_INVALID_ARG:
            return "invalid argument";
        case PICO_ERROR_IO:
            return "I/O error talking to the wireless chip";
        case PICO_ERROR_INSUFFICIENT_RESOURCES:
            return "not enough memory";
        default:
            return "wireless chip error";
    }
}

const char* mik__rp2_cyw43_strerror(int err) {
    static char text[128];
    const char* base = mik__rp2_cyw43_error_text(err);
    if (s_reason[0] == '\0') return base;
    snprintf(text, sizeof(text), "%s (%s)", base, s_reason);
    return text;
}
