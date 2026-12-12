---
title: Troubleshooting
description: Recovering from common Mikro.js problems
---

# Troubleshooting

## Unable to connect to board

- Try a different USB cable. Some cables are charge-only and do not enumerate as a serial device.
- Flip the USB-C connector at the board side. Some boards wire data lines on one orientation only.
- Power-cycle the device (unplug it and plug it in again).
- Make sure that no other program holds the serial port open (Arduino IDE, `idf.py monitor`, `screen`, `minicom`, or another `mikro` session).
- If multiple serial devices are attached, `mikro` can pick the wrong one. Select a specific port with `--port`, for example `mikro flash --port <port>`.
- The firmware can be out of date or missing. Run `mikro flash` to install or update it.
- The device can be crash-looping and restarting before `mikro` opens a session. See [Recovering a crash-looping device](#recovering-a-crash-looping-device).
- If auto-reset does not trigger, force the board into download mode: hold BOOT, tap RESET, and release BOOT. Then run `mikro flash` again.

## Recovering a crash-looping device

If your deployed app crashes on boot, the device restarts before a normal REPL can connect. You have no window to run `mikro clean` or deploy a fix. To solve this, the firmware opens a 500 ms recovery window early in boot. If triggered, the firmware skips autorun and enters the protocol loop, where deploy and REPL commands work normally. Custom firmware can disable this window with `CONFIG_MIKROJS_RECOVERY_WINDOW_MS` (see [Change ESP-IDF settings](/develop/custom-firmware#change-esp-idf-settings)).

When safe mode is active, the device prints this banner:

```
*** SAFE MODE: autorun skipped, dropping to REPL ***
```

In most cases, deploy a fixed version of your app:

```sh
mikro deploy --recover     # reset into safe mode, then deploy the current source
```

`--recover` toggles RTS to reset the chip through the auto-reset circuit and floods the firmware sync sequence during the boot window. It then runs the normal deploy flow over the same session. After deploy completes, the device restarts into the new app and leaves safe mode. After recovery, resume normal work with `mikro dev`.

Two other recovery commands are available:

```sh
mikro clean --recover      # erase the broken app without deploying a new one
mikro console --recover    # open the REPL on the broken device to inspect state first
```

Use `clean --recover` to erase the broken app without deploying a new one. Use `console --recover` to open the REPL and inspect files, environment variables, and heap usage without removing the deployed app.

`mikro dev` intentionally has no `--recover` flag. Recovery is a one-shot operation. After you recover the device with `deploy --recover` or `clean --recover`, run `mikro dev` normally.

The options below are in escalating order. Try the first option. If it does not work, move to the next option.

### 1. Host-driven recovery

```sh
mikro deploy --recover
```

This works on any board with standard auto-reset wiring, which includes most development boards.

### 2. Double-tap reset

Tap the physical RESET button twice within 500 ms. The first reset writes a flag in RTC memory. If a second reset arrives before the window closes, the next boot enters safe mode. While the device is in safe mode, run `mikro deploy` (without `--recover`) to push the fix.

This method needs no host auto-reset wiring, so it works on bare modules.

### 3. Manual reset assist

If `--recover` cannot drive RESET (no auto-reset wiring, a broken transistor, or an unusual USB-serial bridge), assist the reset manually:

1. Hold the RESET button on the board.
2. In another terminal, run `mikro deploy --recover`.
3. Release RESET within 1 second.

The CLI floods sync bytes for 1.5 seconds after opening the port. Releasing RESET during that window boots the firmware while sync bytes are arriving.

### 4. Force ROM bootloader and erase

If safe mode itself fails (corrupt firmware, an early-init crash before the recovery window opens, or a broken LittleFS partition), enter the ESP32 ROM bootloader. The bootloader lives in mask ROM, so it stays reachable regardless of what is on flash.

::: warning Data loss
Back up any data you need before you run `mikro erase`. This command performs a full factory reset and erases the firmware, your app, environment variables, and all stored files.
:::

1. Hold the BOOT button (sometimes labeled IO0).
2. Tap RESET while you hold BOOT.
3. Release BOOT. The chip enters download mode and runs no flash code.
4. Run `mikro erase` to erase the flash memory.
5. Run `mikro flash` to install the firmware again.
6. Run `mikro dev` to deploy your app again.

Boards with USB Serial/JTAG (ESP32-C3, ESP32-C6, ESP32-S3, and similar) usually have only a RESET button. On those boards, tie the exposed BOOT header pin to GND briefly, or let `esptool` enter download mode automatically. `mikro erase` and `mikro flash` trigger auto-entry on most boards without button presses.

## Post-mortem from logs

If [file logging](/config#logfile) was enabled before the crash, a recovered device keeps a rotated log file on its filesystem. The file contains timestamped console output and `ESP_LOG` lines up to the crash.

Pull the logs after recovery:

```sh
mikro logs pull          # stream the current and rotated generations to stdout
mikro logs pull ./logs   # archive both generations as separate files
```

The file logger uses `flush: 'error'` by default, so warn and error lines write to flash immediately and survive a hard crash. Routine `console.log` output is buffered and can be lost if a reset happens before the buffer fills. If you need every line to survive, switch to `flush: 'line'`, which increases flash wear.

::: tip Enable file logging in production
Enable [`logFile: true`](/config#logfile) in your production `mikro.config.ts`. It uses about 2 KB of RAM and rotates within a `2 × maxSize` flash budget, so you can inspect the cause of a crash after recovery.
:::

## PSRAM board reports `board.psram` as 0

ESP32-S3 modules use either quad or octal PSRAM, and the firmware must match the module. If it does not match, the board boots without an error and runs without PSRAM: `board.psram` from `mikro/sys` is `0`, and allocations fall back to internal SRAM.

The generic ESP32-S3 firmware is built for octal PSRAM (N8R8, N16R8, and XIAO ESP32S3). A board with quad PSRAM (such as an N8R2 module) runs without PSRAM on the generic firmware. To use quad PSRAM, flash a [board package](/develop/creating-boards) or [custom firmware](/develop/custom-firmware) built for that board. Those builds start from the Mikro.js chip defaults, which use quad mode.

To enable octal PSRAM in a custom build or board package, set:

```
CONFIG_SPIRAM_MODE_OCT=y
```

- **Board package:** Put the setting in a defaults file listed under `sdkconfig` in `boards.config.ts`. `mikro fw build` starts from fresh settings when that file changes. To force a rebuild of settings, delete the generated `sdkconfig` in `.mikro/` (`.mikro/fw/sdkconfig` for the board at `.`).
- **Custom firmware:** Put the setting in `sdkconfig.defaults`. Then delete the generated `sdkconfig`, run `mikro idf set-target esp32s3`, and build again. ESP-IDF reads `sdkconfig.defaults` only when `sdkconfig` does not exist, so editing it alone has no effect on an existing build.
