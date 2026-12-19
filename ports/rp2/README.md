# Mikro.js on RP2 (Raspberry Pi Pico SDK)

Experimental, not a supported target. This firmware runs the portable Mikro.js runtime on the RP2350 (Pico 2, Pico 2 W) under FreeRTOS and serves the device protocol over USB: `mikro console`, `mikro dev`, `mikro deploy`, `mikro env`, `mikro logs` and `mikro test` work. The app filesystem (LittleFS, 1392 KB) sits in the upper part of the 4 MB flash, and a separate 128 KB LittleFS region above it holds kv, env vars and the device name, the data ESP32 keeps in NVS. `mikro/fs`, file pulls and erase-all never reach that region. Both survive firmware reloads; the layout is in `fs/rp2_fs.h`.

What works:

- `mikro/fs`, `mikro/kv/nvs`, `mikro/kv/rtc` (survives resets and deep sleep, not a power cycle), `mikro/sleep` (deep sleep wakes on the timer or up to four GPIO pins; light sleep on the timer or one GPIO level; see `docs/api/sleep.md`)
- `mikro/gpio`, `mikro/i2c`, `mikro/spi`, `mikro/pwm`, `mikro/neopixel` (PIO), `mikro/i2s` (PIO: `ws` is the GPIO after `bclk`, one direction per port, no PDM), `mikro/uart` (uart1; uart0 is the console)

Not yet: the Pico 2 W's wireless chip (WiFi, networking, OTA updates, BLE and its LED).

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

Hold BOOTSEL, plug in USB, then copy the image to the `RP2350` volume:

```bash
cp build/mikrojs_rp2.uf2 /Volumes/RP2350/
```

Once the firmware runs, picotool can reboot the board and load a new image without the button:

```bash
picotool load -f -x build/mikrojs_rp2.uf2
```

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

A published image carries the notices of what it links: the Pico SDK (BSD-3-Clause), TinyUSB (MIT), FreeRTOS (MIT), LittleFS (BSD-3-Clause), QuickJS-NG (MIT), nanocbor (CC0-1.0), miniz (MIT, `boot/miniz/LICENSE`) and the I2S PIO programs from MicroPython (MIT, `i2s/LICENSE`).

## Size

```bash
arm-none-eabi-size build/mikrojs_rp2.elf
```
