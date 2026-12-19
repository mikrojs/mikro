/* USB descriptors: CDC ACM (interfaces 0 and 1) and the picotool reset
 * interface (2), numbered as the SDK's stdio_usb does. */

#include "pico/unique_id.h"
#include "pico/usb_reset_interface.h"
#include "tusb.h"

/* Without these reset_interface.c compiles to nothing and picotool cannot reset us. */
#if !PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE || !PICO_STDIO_USB_ENABLE_RESET_VIA_BAUD_RATE
#error "define PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE=1 and _VIA_BAUD_RATE=1"
#endif
#if PICO_STDIO_USB_RESET_INTERFACE_SUPPORT_MS_OS_20_DESCRIPTOR
#error "define PICO_STDIO_USB_RESET_INTERFACE_SUPPORT_MS_OS_20_DESCRIPTOR=0"
#endif

/* Raspberry Pi's VID and the Pico SDK CDC PIDs, which picotool looks for. */
#define MIK_USB_VID 0x2E8A
#if PICO_RP2040
#define MIK_USB_PID 0x000A
#define MIK_USB_PRODUCT "Mikro.js RP2040"
#else
#define MIK_USB_PID 0x0009
#define MIK_USB_PRODUCT "Mikro.js RP2350"
#endif

enum { ITF_CDC, ITF_CDC_DATA, ITF_RESET, ITF_COUNT };
enum { STR_LANGID, STR_MANUFACTURER, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_RESET, STR_COUNT };

#define EP_CDC_NOTIF 0x81
#define EP_CDC_OUT 0x02
#define EP_CDC_IN 0x82

#define RESET_DESC_LEN 9
#define CONFIG_DESC_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + RESET_DESC_LEN)

static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    /* 0x0210 would make Windows ask for the MS OS 2.0 descriptor we do not have. */
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = MIK_USB_VID,
    .idProduct = MIK_USB_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = STR_MANUFACTURER,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

static const uint8_t desc_config[CONFIG_DESC_LEN] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_DESC_LEN, 0, 250),
    TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64),
    /* Reset interface: no endpoints, driven by control requests. */
    RESET_DESC_LEN, TUSB_DESC_INTERFACE, ITF_RESET, 0, 0, TUSB_CLASS_VENDOR_SPECIFIC,
    RESET_INTERFACE_SUBCLASS, RESET_INTERFACE_PROTOCOL, STR_RESET,
};

/* The CLI only lists ports with a serial number: the chip's unique ID. */
static char serial_str[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];

static const char* const desc_strings[STR_COUNT] = {
    [STR_MANUFACTURER] = "Raspberry Pi",
    [STR_PRODUCT] = MIK_USB_PRODUCT,
    [STR_SERIAL] = serial_str,
    [STR_CDC] = "Mikro.js console",
    [STR_RESET] = "Reset",
};

const uint8_t* tud_descriptor_device_cb(void) {
    return (const uint8_t*)&desc_device;
}

const uint8_t* tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_config;
}

const uint16_t* tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    /* Header plus the longest string (the 16-char serial and product name). */
    static uint16_t desc[1 + 16];
    uint8_t len = 0;

    if (index == STR_LANGID) {
        desc[1] = 0x0409;
        len = 1;
    } else if (index < STR_COUNT) {
        if (!serial_str[0]) {
            pico_get_unique_board_id_string(serial_str, sizeof(serial_str));
        }
        const char* str = desc_strings[index];
        for (; len < TU_ARRAY_SIZE(desc) - 1 && str[len]; len++) {
            desc[1 + len] = (uint8_t)str[len];
        }
    } else {
        return NULL;
    }

    desc[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * len + 2));
    return desc;
}
