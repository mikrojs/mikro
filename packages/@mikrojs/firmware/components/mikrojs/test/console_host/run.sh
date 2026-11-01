#!/usr/bin/env bash
# Host test for the USB-Serial/JTAG console writes in mik_serial_io.cpp, against
# a fake driver. Needs a C++20 compiler and the quickjs submodule (QUICKJS_DIR
# overrides its path).
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMPONENT="$DIR/../.."
NATIVE="$COMPONENT/../../../native"
QUICKJS_DIR="${QUICKJS_DIR:-$COMPONENT/../../../quickjs/deps/quickjs}"
BUILD="$DIR/.build"
CXX="${CXX:-c++}"

# Point every ESP-IDF header the source includes at the fake.
SHIM="$BUILD/shim"
rm -rf "$SHIM"
for h in driver/uart.h driver/uart_select.h driver/usb_serial_jtag.h \
    driver/usb_serial_jtag_select.h esp_attr.h esp_intr_alloc.h esp_log.h esp_rom_sys.h \
    freertos/FreeRTOS.h freertos/task.h hal/usb_serial_jtag_ll.h nvs.h nvs_flash.h \
    soc/io_mux_reg.h soc/soc_caps.h soc/uart_pins.h; do
    mkdir -p "$SHIM/$(dirname "$h")"
    echo '#include "esp_idf_fake.h"' > "$SHIM/$h"
done

"$CXX" -std=c++20 -O1 -Wall -Wno-unused-function -I"$DIR" -I"$SHIM" -I"$COMPONENT/include" \
    -I"$NATIVE/include" -I"$QUICKJS_DIR" ${MIK_SERIAL_SRC:+"-DMIK_SERIAL_SRC=\"$MIK_SERIAL_SRC\""} \
    "$DIR/usj_stall_host_test.cpp" -o "$BUILD/test"
"$BUILD/test"
