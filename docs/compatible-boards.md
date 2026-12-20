---
title: Compatible Boards
description: ESP32 and Raspberry Pi Pico 2 development boards that work with Mikro.js
---

# Compatible Boards

## Requirements

- **Chip**: one of the chips listed under [Chip support](#chip-support)
- **Flash**: at least 4 MB

RAM is determined by the chip and module: 384-520 KB of internal SRAM, shared by the runtime, WiFi/BLE stacks, your app, and every loaded module. PSRAM variants (ESP32-S3, ESP32-C5, ESP32 WROVER) add external SPI memory in the same package, which lets larger apps use memory beyond the SRAM budget. The RP2350 has 520 KB of internal SRAM; Mikro.js does not use external PSRAM on RP2350 boards.

## Chip support

| Chip     | Notes                                                                                                                                                                                                                                                                                               |
| -------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| ESP32‑C6 | **Recommended.** Primary development chip. WiFi 6, BLE 5, Thread/Zigbee.                                                                                                                                                                                                                            |
| ESP32‑S3 | **Recommended.** PSRAM variants fit larger apps.                                                                                                                                                                                                                                                    |
| ESP32‑C5 | **Recommended.** Dual-band WiFi 6 and BLE 5. Requires PSRAM for the standard Mikro.js configuration (WiFi + BLE concurrently); 5 GHz needs [`wifi.country`](/config#wifi-country) set.                                                                                                              |
| ESP32    | **Supported.** Prefer WROVER variants (4–8 MB PSRAM) over WROOM. On boards without PSRAM, use leaner `--features` images (see below).                                                                                                                                                               |
| ESP32‑C3 | **Limited support.** Good fit for GPIO, timers, sensors, and BLE. Not enough RAM for HTTPS or memory intensive applications.                                                                                                                                                                        |
| RP2350   | **Experimental.** Raspberry Pi Pico 2 and Pico 2 W (the original RP2040 Pico is not supported). WiFi, BLE, networking, and over-the-air updates work on the Pico 2 W only. No Matter, and no [board packages](/develop/creating-boards) or [custom firmware](/develop/custom-firmware) of your own. |

On an ESP32 board without PSRAM, flash a leaner image to save RAM:

- WiFi only: `mikro flash --features no-ble` (Bluetooth reserves more than 50 KB of RAM at startup even when unused).
- BLE only: `mikro flash --features no-wifi` (frees about 17 KB of RAM).
- Neither radio: `mikro flash --features min`.

RP2350 boards do not have `--features` variants. Mikro.js ships two RP2350 images, selected with `--board`: `pico2w` for the Pico 2 W, and `pico2` for the Pico 2 and other RP2350 boards without a radio. See [Flashing RP2350 boards](/cli#rp2350-boards).

## Tested

| Board                     | Chip     | Flash | PSRAM | Link                                                                                  |
| ------------------------- | -------- | ----- | ----- | ------------------------------------------------------------------------------------- |
| Seeed Studio XIAO ESP32C6 | ESP32‑C6 | 4 MB  | -     | [seeedstudio.com](https://www.seeedstudio.com/Seeed-Studio-XIAO-ESP32C6-p-5884.html)  |
| Seeed Studio XIAO ESP32S3 | ESP32‑S3 | 8 MB  | 8 MB  | [seeedstudio.com](https://www.seeedstudio.com/XIAO-ESP32S3-p-5627.html)               |
| Seeed Studio XIAO ESP32C5 | ESP32‑C5 | 8 MB  | 8 MB  | [seeedstudio.com](https://www.seeedstudio.com/Seeed-Studio-XIAO-ESP32-C5-p-6573.html) |
| Seeed Studio XIAO ESP32C3 | ESP32‑C3 | 4 MB  | -     | [seeedstudio.com](https://www.seeedstudio.com/Seeed-XIAO-ESP32C3-p-5431.html)         |
| Raspberry Pi Pico 2       | RP2350   | 4 MB  | -     | [raspberrypi.com](https://www.raspberrypi.com/products/raspberry-pi-pico-2/)          |
| Raspberry Pi Pico 2 W     | RP2350   | 4 MB  | -     | [raspberrypi.com](https://www.raspberrypi.com/products/raspberry-pi-pico-2/)          |

## Other boards

Any board with a supported chip and at least 4 MB of flash is expected to work, regardless of manufacturer (Adafruit, SparkFun, Waveshare, LILYGO, WeAct, or generic DevKits). Only the boards listed above are tested. If you test another board, [report it on GitHub](https://github.com/mikrojs/mikro/issues).

Other RP2350 boards without a radio can run the `pico2` image (flash beyond 4 MB is unused). On RP2350B boards, only GPIO 0 to 29 are available. The `pico2w` image works only with the Raspberry Pi Pico 2 W's wireless hardware.

The generic ESP32-S3 firmware is built for octal PSRAM (N8R8, N16R8). S3 boards with quad PSRAM, such as N8R2, run without their PSRAM on it and need a [board package](/develop/creating-boards) or [custom firmware](/develop/custom-firmware) to use it; see [Troubleshooting](/troubleshooting#psram-board-reports-board-psram-as-0).
