#include <cstring>
#include <string>

#include "mikrojs/mikrojs.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"

/* Runtime-wide exclusive GPIO pin claims. Only touched from the JS task, so no
 * locking. Owners are static strings, so the table never frees anything. */

/* 72: the RP2 port maps the Pico 2 W radio's GPIOs to 64 and up. */
#define MIK__GPIO_MAX 72

static const char* s_owner[MIK__GPIO_MAX] = {};

static bool mik__gpio_tracked(int gpio) {
    return gpio >= 0 && gpio < MIK__GPIO_MAX;
}

bool MIK_ClaimGpio(int gpio, const char* owner) {
    if (!owner) return false;
    if (!mik__gpio_tracked(gpio)) return true;
    if (s_owner[gpio]) return false;
    s_owner[gpio] = owner;
    return true;
}

void MIK_ReleaseGpio(int gpio, const char* owner) {
    /* A stale release from one module must not free another module's claim. */
    if (owner && mik__gpio_tracked(gpio) && s_owner[gpio] && strcmp(s_owner[gpio], owner) == 0) {
        s_owner[gpio] = nullptr;
    }
}

const char* MIK_GpioOwner(int gpio) {
    return mik__gpio_tracked(gpio) ? s_owner[gpio] : nullptr;
}

/* Owners are class names ("by Pwm"), except the pins the firmware holds from
 * boot: "by the console", "by the flash", "by the PSRAM". */
static std::string mik__gpio_in_use_message(int gpio, const char* owner) {
    std::string message = "GPIO " + std::to_string(gpio) + " is already in use by ";
    if (strcmp(owner, "psram") == 0) return message + "the PSRAM";
    if (strcmp(owner, "console") == 0 || strcmp(owner, "flash") == 0) message += "the ";
    return message + owner;
}

JSValue MIK_ClaimGpios(JSContext* ctx, const int* gpios, int count, const char* owner) {
    for (int i = 0; i < count; i++) {
        if (MIK_ClaimGpio(gpios[i], owner)) continue;
        const char* holder = MIK_GpioOwner(gpios[i]);
        JSValue error = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, error, "name", JS_NewString(ctx, "GpioInUse"));
        JS_SetPropertyStr(ctx, error, "owner", JS_NewString(ctx, holder));
        std::string message = mik__gpio_in_use_message(gpios[i], holder);
        JS_SetPropertyStr(ctx, error, "message",
                          JS_NewStringLen(ctx, message.data(), message.size()));
        MIK_ReleaseGpios(gpios, i, owner);
        return mik__result_err_obj(ctx, error);
    }
    return JS_UNDEFINED;
}

void MIK_ReleaseGpios(const int* gpios, int count, const char* owner) {
    for (int i = 0; i < count; i++) MIK_ReleaseGpio(gpios[i], owner);
}
