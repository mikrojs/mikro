# Mikro.js on RP2 (Raspberry Pi Pico SDK)

Experimental, not a supported target. This firmware runs the portable Mikro.js runtime on the RP2350 (Pico 2, Pico 2 W) under FreeRTOS and serves the device protocol over USB: `mikro console`, `mikro dev`, `mikro deploy`, `mikro env`, `mikro logs` and `mikro test` work. The app filesystem (LittleFS, 1392 KB) sits in the upper part of the 4 MB flash, and a separate 128 KB LittleFS region above it holds kv, env vars, the device name and OTA state, the data ESP32 keeps in NVS. `mikro/fs`, file pulls and erase-all never reach that region. Both survive firmware reloads; the layout is in `fs/rp2_fs.h`.

What works:

- `mikro/fs`, `mikro/kv/nvs`, `mikro/kv/rtc` (survives resets and deep sleep, not a power cycle), `mikro/sleep` (deep sleep wakes on the timer or up to four GPIO pins; light sleep on the timer or one GPIO level; see `docs/api/sleep.md`)
- `mikro/gpio`, `mikro/i2c`, `mikro/spi`, `mikro/pwm`, `mikro/neopixel` (PIO), `mikro/i2s` (PIO: `ws` is the GPIO after `bclk`, one direction per port, no PDM), `mikro/uart` (uart1; uart0 is the console)
- Pico 2 W only: `mikro/wifi` as a station and as an access point (at 192.168.4.1, handing out up to 8 addresses; hidden networks are refused, `maxConnections` is not applied, `deauthStation()` and the inactive timeout are not supported, and a station's RSSI reads 0), `mikro/udp` (IPv4 and IPv6, multicast, broadcast), `mikro/sntp` (the time is lost on a chip reset), `mikro/http/request` (fetch over HTTP and HTTPS), `mikro/http/server`, `mikro/ble` (NimBLE: peripheral and broadcaster, as on ESP32; the address is a static random one from the board's unique ID, and `txPower` is not supported), and the onboard LED as `DigitalOut(64)` (it sits on the radio's WL_GPIO0; only DigitalOut takes it)

Pico 2 W: over-the-air app updates from `mikro/ota/client`, with the same trial and rollback as the ESP32 (the install core is shared; see `examples/ota`).

Not yet: WPA3-only networks.

On a Pico 2 W, GPIO 23, 24, 25 and 29 belong to the wireless chip and are refused with `GpioInUse`.

The RP2040 is not a target: it has too little RAM (about 72 KB of JS memory was left after the runtime started in an early build) and cannot map PSRAM, and the port no longer builds for it.

## Prerequisites

The [Pico SDK](https://github.com/raspberrypi/pico-sdk) 2.2.0 or later. `PICO_SDK_PATH` points to it, and `.envrc` defaults it to `~/pico-sdk`.

The Arm GNU toolchain:

```bash
brew install --cask gcc-arm-embedded
```

picotool, which the SDK uses to write the UF2:

```bash
brew install picotool
```

Workspace dependencies, from the repo root:

```bash
pn install
```

The port's submodules (FreeRTOS keeps its RP2350 port in a nested one):

```bash
git submodule update --init ports/rp2/deps
```

```bash
git -C ports/rp2/deps/FreeRTOS-Kernel submodule update --init portable/ThirdParty/Community-Supported-Ports
```

## Build

From `ports/rp2/`. `MinSizeRel` matches the `-Os` the ESP32 firmware builds with. The default board is `pico2_w`.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=MinSizeRel
```

```bash
cmake --build build
```

## Flash

From `ports/rp2/`:

```bash
pn mikro flash --build-dir build
```

`mikro flash` copies the image to the `RP2350` drive of a board already in BOOTSEL mode. A board that runs Mikro.js gets the image with picotool when it is installed; without picotool, `mikro flash` reboots the board into BOOTSEL mode and copies the image to the drive. A board with no Mikro.js on it has to be put in BOOTSEL mode by hand: hold BOOTSEL while you plug it in, then run the command.

The released images ship with `mikro`: `pn mikro flash --board pico2w` or `--board pico2` (see `docs/cli.md`).

## Connect

USB carries only the device protocol. From the repo root:

```bash
pn mikro console
```

Or, from an app directory such as `examples/blank`:

```bash
pn mikro dev
```

The app restarts in place when a session ends or after a deploy. A chip reset would also reset the USB controller and drop the host's port, which on ESP32 survives a restart. A panic, `sys.restart()` and the watchdog still reset the chip: only a reset reliably undoes whatever state the failing app left behind.

SDK `printf`, panics and asserts go to UART0 (GP0 TX, GP1 RX, 115200 baud).

## Licences

A published image carries the notices of what it links: the Pico SDK (BSD-3-Clause), TinyUSB (MIT), FreeRTOS (MIT), LittleFS (BSD-3-Clause), QuickJS-NG (MIT), nanocbor (CC0-1.0), miniz (MIT, `boot/miniz/LICENSE`) and the I2S PIO programs from MicroPython (MIT, `i2s/LICENSE`). A Pico 2 W image also links the cyw43 driver, whose `LICENSE.RP` grant allows it only on Raspberry Pi silicon, lwIP (BSD-3-Clause), the DHCP server from pico-examples (MIT, `wifi/dhcpserver/LICENSE`), Mbed TLS (Apache-2.0, text in the SDK's `lib/mbedtls/LICENSE`), Apache NimBLE (Apache-2.0, with its `NOTICE`), root certificates from Mozilla's CA store (MPL-2.0), and the Broadcom-copyrighted CYW43439 firmware.

## Size

```bash
arm-none-eabi-size build/mikrojs_rp2.elf
```
