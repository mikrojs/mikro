---
title: CLI Reference
description: Complete reference for the mikro command-line tool
---

# CLI Reference

The `mikro` CLI is the main tool for building, deploying, and managing Mikro.js projects.

::: tip Tip: run `mikro` without `pnpm` or `npx`
The commands on this page are written as `mikro <command>`. To run them that way, install the shell helper once with [`mikro shell install`](#mikro-shell-install). Without the shell helper, put the package manager's runner first: `pnpm mikro dev`, `npx mikro dev`, `yarn mikro dev` or `bunx mikro dev`.
:::

## mikro dev

Start development mode with live reload. Builds your TypeScript, deploys it to the device over serial, and watches for changes. Every time you save a file, the new code is sent to the device within seconds.

```sh
mikro dev [ENTRY]
```

| Option             | Description                                                                                                                                     |
| ------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `ENTRY`            | Entry file (default: `main` field in `package.json`)                                                                                            |
| `-p, --port PORT`  | Serial port (auto-detected if omitted)                                                                                                          |
| `--env-file FILE`  | Make the device's variables match this file, deleting the others; can be repeated. See [Copying to the device](/environment-variables#env-file) |
| `--force-deploy`   | Force full deploy, ignoring cached checksums                                                                                                    |
| `--no-watch`       | Deploy once and stay attached without watching for file changes                                                                                 |
| `--no-hooks`       | Skip `mikro.predeploy` hooks from `package.json`                                                                                                |
| `--no-minify`      | Skip minification                                                                                                                               |
| `--no-bytecode`    | Skip bytecode compilation                                                                                                                       |
| `--loglevel LEVEL` | Log level: `none`, `error`, `warn`, `info`, `debug`. Default: `debug`                                                                           |
| `-y, --yes`        | Skip confirmation prompts                                                                                                                       |

See [Build options](#build-options) for details on `--no-minify`, `--loglevel`, and other build flags.

If the app declares a [config schema](/ota#device-config), each deploy round ships the
manifest the config defaults live in, so `ota.config()` works without a registry. Per-device
values beyond the defaults come from a registry check-in.

To run on the host simulator instead of a device, use [`mikro sim dev`](#mikro-sim).

## mikro deploy

One-shot deploy to a connected device. This is treated as a production deployment: `MIKRO_ENV` is set to `"production"` and `--loglevel` defaults to `info` (stripping `console.debug` calls from the build).

The build is staged over the cable and installed at the next boot, before the app loads, so a deploy succeeds even when the running app has fragmented the device's heap. The deploy restarts the device, waits for it to come back, and reports the install outcome; on failure the previous app keeps running.

If the app declares a [config schema](/ota#device-config), the deployed build carries the
schema defaults in its manifest, and `ota.config()` reads them until a registry delivers a
document. The deploy also drops config-pairing state left over from a previous OTA install
cycle (a staged or rollback document, a running trial, the last failure report); the delivered document itself is
kept, and its version stamp decides whether the new build still reads it.

```sh
mikro deploy [ENTRY]
```

| Option             | Description                                                                                                                                     |
| ------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `ENTRY`            | Entry file (default: `main` field in `package.json`)                                                                                            |
| `-p, --port PORT`  | Serial port (auto-detected if omitted)                                                                                                          |
| `--env-file FILE`  | Make the device's variables match this file, deleting the others; can be repeated. See [Copying to the device](/environment-variables#env-file) |
| `--console`        | Attach console after deploy and restart device                                                                                                  |
| `--recover`        | Reset into safe mode before deploying. See [Troubleshooting](/troubleshooting#recovering-a-crash-looping-device)                                |
| `--no-restart`     | Stage the build without restarting; it installs at the next device boot                                                                         |
| `--no-hooks`       | Skip `mikro.predeploy` hooks from `package.json`                                                                                                |
| `--no-minify`      | Skip minification                                                                                                                               |
| `--loglevel LEVEL` | Log level: `none`, `error`, `warn`, `info`, `debug`. Default: `info`                                                                            |
| `-y, --yes`        | Skip confirmation prompts                                                                                                                       |
| `--json`           | Output as JSON                                                                                                                                  |

See [Build options](#build-options) for details on `--no-minify`, `--loglevel`, and other build flags.

## mikro build

Build your app without deploying. Produces a build directory with bundled and optionally bytecode-compiled output.

```sh
mikro build [ENTRY] [-o DIR]
```

| Option              | Description                                                          |
| ------------------- | -------------------------------------------------------------------- |
| `ENTRY`             | Entry file (default: `main` field in `package.json`)                 |
| `-o, --out-dir DIR` | Output directory (default: `.mikro/build` in the project root)       |
| `--no-minify`       | Skip minification                                                    |
| `--no-bytecode`     | Skip bytecode compilation                                            |
| `--loglevel LEVEL`  | Log level: `none`, `error`, `warn`, `info`, `debug`. Default: `info` |
| `--json`            | Output as JSON                                                       |

The output directory is deleted and recreated on every build. The default is inside the hidden `.mikro/` directory; to write somewhere you can browse, pass `-o`, for example `mikro build -o out`.

A directory passed with `-o` gets a `.mikro-build` marker file. The build deletes an existing directory only if it is empty or has this marker, so `mikro build -o .` or `-o src` fails instead of deleting your files.

See [Build options](#build-options) for details on `--no-minify`, `--loglevel`, and other build flags.

## mikro flash

Flash the Mikro.js runtime firmware to a device. You only need to do this once per board, or when updating Mikro.js.

```sh
mikro flash
```

| Option                | Description                                                                                                                                                                                                                                                                                      |
| --------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `-p, --port PORT`     | Serial port path (auto-detected if omitted; accepts device paths only)                                                                                                                                                                                                                           |
| `--chip CHIP`         | The device chip (for example `esp32c6`). Detected from the connected device if omitted                                                                                                                                                                                                           |
| `--board BOARD`       | Board name, for example `@acme/devboard` or `esp32c6-generic` (see resolution order below)                                                                                                                                                                                                       |
| `--features FEATURES` | Flash the leanest of the board's [images](/develop/creating-boards#leaner-images) with these features: comma-separated list (`wifi`, `wifi,ble`), `no-<feature>` for the full image without that feature (`no-ble`, `no-ble+no-wifi`), `min` for the leanest image, or `full` for the full image |
| `--build-dir DIR`     | Path to a local ESP-IDF build directory, or an RP2 build's folder or `.uf2` file                                                                                                                                                                                                                 |
| `--from URL`          | URL of a `.tar.gz` firmware archive created by [`mikro fw pack`](#mikro-fw-pack), flashed as it is                                                                                                                                                                                               |
| `--baud BAUD`         | Baud rate for flashing with esptool (default: `460800`)                                                                                                                                                                                                                                          |
| `-y, --yes`           | Skip confirmation prompt                                                                                                                                                                                                                                                                         |
| `--force`             | Flash over custom firmware, or when the new partition table moves or shrinks the app filesystem, which erases its files. Skips reading the device first, so it drops the board name on a generic-firmware device and flashes the full image when `--features` is omitted                         |

When `--board` is omitted, `mikro flash` picks the board in this order:

1. `board` in `mikro.config.ts`.
2. The board package in the project dependencies (matching the connected chip when several exist).
3. The board name previously flashed onto a generic firmware device.
4. The generic board for the detected chip (`<chip>-generic`).

When `--features` is omitted, a reflash keeps the image variant that the device already runs (except with `--force`, which flashes `full`).

The generic ESP32 boards include leaner and specialized images:

| `--features` value | Image flashed    | Chips                        | Purpose                                   |
| ------------------ | ---------------- | ---------------------------- | ----------------------------------------- |
| `wifi`             | `no-ble`         | All ESP32 chips              | Apps with `mikro/wifi` and no `mikro/ble` |
| `ble`              | `no-wifi`        | ESP32                        | Apps with `mikro/ble` and no `mikro/wifi` |
| `min`              | `no-ble+no-wifi` | All ESP32 chips              | Apps that use neither radio               |
| `matter`           | `matter`         | ESP32-C5, ESP32-C6, ESP32-S3 | Apps with `mikro/matter` (no `mikro/ble`) |

If an app needs a feature that the device firmware lacks, `mikro dev` and `mikro deploy` stop and print the `--features` command to flash. `mikro test` skips the test files that need it and reports them as skipped. It stops only for a feature listed in [`features`](/config#features) in `mikro.config.ts`.

On a module with more flash than the firmware was built for, generic firmware, board package images, and `--from` firmware expand the [app filesystem](/developing-for-microcontrollers#filesystem) to use the remaining flash, up to 16 MB. This applies when `user` is the last partition, as in the default partition table.

Reflashing generic firmware or a board package image writes only changed sectors. It skips the bootloader and partition table when the device already has them. When the device runs the same image and version, `mikro flash` writes only the 4 KB sectors that differ. The flash is checked first each time, so a device that holds something else gets the whole file. `--force` skips reading the device and writes the full app image. `--build-dir` and `--from` always write every file.

### RP2350 boards

A Raspberry Pi Pico 2 or Pico 2 W takes a UF2 image, and the two boards need different images: `--board pico2w` for the Pico 2 W, and `--board pico2` for the Pico 2 and other RP2350 boards without a radio. A board that runs Mikro.js keeps the board it reports, so a reflash needs no `--board`.

A board that is already in BOOTSEL mode gets the image copied to its `RP2350` drive. For a running board, `mikro flash` uses [picotool](https://github.com/raspberrypi/picotool) when it is installed, and picotool reboots the board into BOOTSEL mode by itself. Without picotool, or when picotool fails, `mikro flash` reboots the board into BOOTSEL mode over USB and copies the image to the drive that the board mounts. A UF2 flash keeps the app's files and stored settings. `--from` takes an RP2 archive from `mikro fw pack` too. `--baud` is for ESP32 boards only.

A new board has no Mikro.js to reboot it. Hold the BOOTSEL button while you plug it in, then run `mikro flash`. If no other serial device is connected and no board is configured, `mikro flash` asks which board to flash. With `--yes`, without a terminal, or with another serial device connected, pass `--board` (or set `board` in `mikro.config.ts`):

```sh
mikro flash --board pico2w
```

`mikro erase` on an RP2350 board needs picotool. After an erase, the board stays in BOOTSEL mode. Unless `--board` or `mikro.config.ts` sets the board, `mikro flash` asks which board to flash again.

::: tip
`--build-dir` and `--from` are mutually exclusive. Use `--build-dir` for firmware you built from source, and `--from` for a shared archive. To flash firmware from another Mikro.js version, install that version of `mikro` and run `mikro flash`.
:::

## mikro idf

Run ESP-IDF's `idf.py` to build and flash [custom firmware](/develop/custom-firmware):

```sh
mikro idf set-target esp32c6
mikro idf build flash monitor
```

If you do not pass `-B` or `--build-dir`, `mikro idf` prepends `-B .mikro/build-fw` (or `-B .mikro/build-fw-<folder>` for a firmware project in a subfolder). All other arguments pass to `idf.py` unchanged.

When `idf.py` is not on `PATH`, the command runs it through [EIM](https://docs.espressif.com/projects/idf-im-ui/en/latest/) with `eim run`, which activates ESP-IDF first. It exits with `idf.py`'s exit code.

In a firmware project (a folder with a `CMakeLists.txt`), `mikro idf` resolves `@mikrojs/firmware` from the project and passes `-DMikroFirmware_DIR` to `idf.py` for `find_package(MikroFirmware ...)`. A firmware project does not build with plain `idf.py`, so use `mikro idf` for every step, including `flash` and `monitor`.

## mikro fw

### mikro fw pack

Build a [custom firmware](/develop/custom-firmware) project and pack it into a `.tar.gz` archive for [`mikro flash --from`](#mikro-flash). The archive contains `flasher_args.json`, the binary files it lists, and `firmware.json`. For an RP2 board it contains `firmware.json` and `mikrojs.uf2`. Run it in the project folder. In a [board package](/develop/creating-boards), it runs `mikro fw build` first and packs each board image. A board that [runs the generic firmware](/develop/creating-boards#boards-on-the-generic-firmware) writes `firmware.json` and no archive because its image ships with `mikro`.

```sh
mikro fw pack
```

| Option          | Description                                                                                                                                                                                                     |
| --------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--out FILE`    | Output path for the archive (default: `./mikro-fw-<name>-<chip>.tar.gz`, without the chip when the name already ends with it or is `<chip>-generic`, or `./mikro-fw-<chip>.tar.gz` for firmware without a name) |
| `--board BOARD` | In a board package, pack only this board: its key in `boards.config.ts` (`./t-display`, or `t-display`) or its name. A bare `--board` asks which, or without a terminal lists the boards                        |
| `--parallel N`  | In a board package, build up to N images at once, as [`mikro fw build --parallel`](#mikro-fw-build) does                                                                                                        |

### mikro fw build

Build the boards in a [board package](/develop/creating-boards)'s `boards.config.ts`, write each image into the folder that the board's `firmware` export points to, and run the `mikro fw check` checks. Run this command inside the board package.

- Each board builds from a generated project in `.mikro/fw-<board>` into `.mikro/build-fw-<board>` (or `.mikro/fw` and `.mikro/build-fw` for the board at `.`).
- Board packages run `mikro fw build` in `prepack`, so `npm pack` and `npm publish` include fresh images.
- New images replace a board's image folder only after all images for that board succeed, so a failed build keeps the previous images.
- Before building, the command stops if the target folder contains files other than that board's images.
- A board that [runs the generic firmware](/develop/creating-boards#boards-on-the-generic-firmware) needs no ESP-IDF: `mikro fw build` only writes its `firmware.json`.

```sh
mikro fw build
```

| Option          | Description                                                                                                                                                                                                      |
| --------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--board BOARD` | Build only this board (`./t-display`, `t-display`, or board name). A bare `--board` prompts interactively or lists boards in non-interactive mode                                                                |
| `--image IMAGE` | Build only this image (`full` or a [leaner image](/develop/creating-boards#leaner-images)) and keep other images. A bare `--image` prompts or lists images. Refused on boards that run the generic firmware      |
| `--parallel N`  | Build up to N images at once across all boards (for example `--parallel 4`). Logs write beside each build folder, for example `.mikro/build-fw+no-ble.log` for the board at `.`. On failure, no new builds start |
| `--flash`       | Flash the built image after building. Requires a single board (`--board` in multi-board packages) and `--image` when the board has leaner images                                                                 |
| `--force`       | With `--flash`, flash over custom firmware, or when the new partition table moves or shrinks the app filesystem, which erases its files                                                                          |

### mikro fw list

List the boards in a [board package](/develop/creating-boards)'s `boards.config.ts` and their images, one line per board. A board that [runs the generic firmware](/develop/creating-boards#boards-on-the-generic-firmware) shows the generic board instead (`runs esp32-generic`). With `--json`, it prints JSON for CI matrices that run `mikro fw build --board <board> --image <image>`. A generic board has `firmware` and no `images`, so a CI matrix built from `images` has no job for it; a plain `mikro fw build` (such as in `prepack`) writes its `firmware.json`.

```sh
mikro fw list
```

### mikro fw check

Check a board package's `boards.config.ts`, its `firmware` exports, and its built images. It verifies that exports match the config and that each image is built, complete, named correctly, compatible with the CLI, up to date, and included in `files`. It exits non-zero if any check fails.

```sh
mikro fw check
```

## mikro ls

List connected devices. Each line shows the device's name, its serial port path, and details:

```sh
mikro ls
```

```
swift-otter  /dev/tty.usbmodem1101  (chip=esp32c6, id=2m68224yym)
```

The name is the [name](#mikro-name) the device reports for itself if one is set, otherwise its stable device ID. `id` is that same device ID as the firmware reports it; `chip` appears once you've connected to the device at least once.

| Option   | Description                                                                                          |
| -------- | ---------------------------------------------------------------------------------------------------- |
| `--json` | Output as JSON (includes `name`, `deviceName`, `deviceId`, `serialNumber`, `chip`, and USB metadata) |

## mikro name

Give a device a memorable name. The device stores it itself, so it travels with the board: plug it into another machine and it still answers to the same name, and a registry the device is enrolled with shows the same one.

```sh
mikro name              # show the connected device's name (no flags)
mikro name show         # show the name (accepts --port and --json)
mikro name set [NAME]   # set the name (omit NAME for an adjective-animal suggestion, such as swift-otter)
mikro name unset        # clear the name
```

| Option            | Description                                                                                            |
| ----------------- | ------------------------------------------------------------------------------------------------------ |
| `-p, --port PORT` | Device to act on (path, serial, or name). Defaults to the only connected device (`show`/`set`/`unset`) |
| `--json`          | Output as JSON (`show`/`set`/`unset`)                                                                  |

Because the name is written to the device, these commands require a connected device. You can also run `/name set <name>` and `/name unset` inside `mikro console` or `mikro dev`.

A device with no name set shows its device ID instead. The suggestion offered by `mikro name set` is only stored when you set it, so upgrading the CLI never renames a board automatically.

Devices enrolled with an update registry are always named. If you omit `--name`, `mikro ota enroll` writes a name automatically. Renames on either side sync at the next check-in.

For most commands, `--port` accepts a device path, name, serial number, or device ID. `mikro flash` and `mikro erase` require a serial device path.

## mikro matter

Give a device on the Matter image a pairing code that stays the same after `matter.decommission()`, so a printed label keeps working. The CLI derives the code from the device ID and a secret in [`matter.json`](/api/matter#pairing), and writes only the code to the device, over USB.

```sh
mikro matter provision        # write the device's pairing code and restart the device
mikro matter code             # show the code this computer gave the connected device
mikro matter code --device ID # show a provisioned device's code without a connection
mikro matter rotate           # give the device a new code and restart the device
mikro matter decommission     # remove the device from every home and restart the device
```

| Option            | Description                                                                     |
| ----------------- | ------------------------------------------------------------------------------- |
| `-p, --port PORT` | Device to act on (path, serial, or name). Defaults to the only connected device |
| `--device ID`     | Device ID to show the pairing code for, without a connection (`code`)           |
| `--svg FILE`      | Also write the QR code to FILE as SVG (`code`, `provision`, `rotate`)           |
| `-y, --yes`       | Skip the confirmation prompt (`decommission`)                                   |
| `--json`          | Output as JSON                                                                  |

`provision` writes the pairing code this computer gave the device before, or its first code the first time, so running `provision` again after an erase restores the same code. On a device that made a random code, `provision` replaces that code.

`rotate` gives the device a new pairing code and restarts the device; the old code no longer works for the next pairing. `rotate` does not unpair the device: homes the device already belongs to stay paired until `matter.decommission()`. To change the code and unpair the device, run `mikro matter rotate`, then `mikro matter decommission`.

`decommission` works only while Matter is running on the device. To reset a device whose app can't start Matter, run `mikro erase`, `mikro flash --features matter`, and `mikro matter provision`.

Inside `mikro console` or `mikro dev`, `/matter code`, `/matter provision`, `/matter rotate` and `/matter decommission` do the same without leaving the console, and `/matter` alone shows the code this computer gave the connected device. `/matter decommission` asks no confirmation.

`matter.json` holds the secret and a generation counter for each provisioned device. `code --device` works only for devices listed in `matter.json`; to use those codes on another computer, copy `matter.json` to that computer's config folder. The QR payload assumes vendor ID `0xFFF1`, product ID `0x8000`, and pairing over BLE and the network; the manual code does not depend on those settings.

## mikro console

Connect to the device's serial console. Shows runtime output and provides a REPL for interactive evaluation.

```sh
mikro console
```

| Option            | Description                                                                                                                                        |
| ----------------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| `-p, --port PORT` | Serial port (auto-detected if omitted)                                                                                                             |
| `--recover`       | Reset into safe mode before connecting (inspect a crash-looping device). See [Troubleshooting](/troubleshooting#recovering-a-crash-looping-device) |
| `-y, --yes`       | Skip confirmation prompts                                                                                                                          |

## mikro logs

Read or follow device logs. Three subcommands:

- `mikro logs tail` — live stream from the wire (no `logFile` required).
- `mikro logs pull` — read the on-device file written by the file logger (requires [`logFile`](/config#logfile) in `mikro.config.ts`).
- `mikro logs reset` — clear the on-device log files (requires [`logFile`](/config#logfile) in `mikro.config.ts`).

### mikro logs tail

Stream console output from the device without an interactive REPL. Useful for monitoring a running app or piping output to other tools.

```sh
mikro logs tail
```

| Option            | Description                                                                                     |
| ----------------- | ----------------------------------------------------------------------------------------------- |
| `-p, --port PORT` | Serial port (auto-detected if omitted)                                                          |
| `-r, --restart`   | Restart the device when it first connects                                                       |
| `--loglevel`      | Drop device output below this level: `none`, `error`, `warn`, `info`, `debug` (default `debug`) |

If the device is not connected, the command waits for it. If the device disconnects, the command waits for it to return. This lets you follow a device that uses deep sleep: a chip on its built-in USB Serial/JTAG port disconnects while it sleeps and connects again when it wakes.

After the first connection the command stays on that device, also when another device connects.

The command runs until you stop it with Ctrl+C, or until one of these problems ends it:

- There is no `--port` and more than one device to choose from.
- Another program holds the port.
- The port is listed but does not open.

Status lines go to stderr, so piped output holds device output only. While it waits, the command prints what it waits for and each other device that is connected. If the device you expected shows up as another device, check the `--port` value.

```
Waiting for kitchen-sensr…
Found another device: kitchen-sensor (chip=esp32c6, id=2m68224yym) on /dev/cu.usbmodem1101
```

If no device has connected after 10 seconds, the command prints a link to [Troubleshooting](/troubleshooting) and keeps waiting.

The device does not keep output for a host that is not connected. After a wake, the output from before your computer has found the device is lost, and a wake that ends sooner than that prints nothing. To read that output, turn on the file logger ([`logFile`](/config#logfile)). It writes the most recent output to the device, and `mikro logs pull` reads it while the device is awake.

### mikro logs pull

Pull the on-device log file written by the file logger. With no destination, the log is streamed to stdout — older rotated content first, then the current generation, so the output is chronological. With a destination directory, both `log.txt` and `log.txt.1` (if present) are written there as separate files.

```sh
# Stream to stdout
mikro logs pull

# Pipe through tools
mikro logs pull | grep ERROR

# Archive both generations
mikro logs pull ./forensics
```

| Option            | Description                            |
| ----------------- | -------------------------------------- |
| `DEST`            | Optional directory to write files into |
| `-p, --port PORT` | Serial port (auto-detected if omitted) |

The file logger flushes and releases its handle while the file is streamed off, so the pull sees a consistent snapshot. Any log lines emitted during the transfer are dropped; in practice this is a sub-second window.

### mikro logs reset

Clear the on-device log files. The device deletes both `log.txt` and `log.txt.1` and reopens a fresh, empty log. The running app is not interrupted and the device is not restarted.

```sh
mikro logs reset
```

| Option            | Description                            |
| ----------------- | -------------------------------------- |
| `-p, --port PORT` | Serial port (auto-detected if omitted) |

## mikro test

Run on-device tests. Discovers `*.test.ts` files, deploys them, and reports structured results. Each file runs in a fresh runtime with a full heap, so tests are isolated from each other.

```sh
mikro test [PATH_OR_PATTERN...]
```

| Option                  | Description                                                                                                                                     |
| ----------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `PATH_OR_PATTERN...`    | One or more test file paths or glob patterns (default: `**/*.test.ts`)                                                                          |
| `-p, --port PORT`       | Serial port (auto-detected if omitted)                                                                                                          |
| `--env-file FILE`       | Make the device's variables match this file, deleting the others; can be repeated. See [Copying to the device](/environment-variables#env-file) |
| `--no-minify`           | Skip minification                                                                                                                               |
| `--no-bytecode`         | Skip bytecode compilation                                                                                                                       |
| `-t, --timeout MS`      | Per-file timeout in ms (default: `60000`)                                                                                                       |
| `-u, --update-heap`     | Overwrite committed heap snapshots with this run's measurements, boot figures included                                                          |
| `--heap-tolerance SIZE` | Heap drift below which a snapshot is neither flagged nor rewritten                                                                              |
| `--diagnostics`         | Show per-test heap progress and supervisor announcements                                                                                        |
| `--isolate`             | Restart the device before every file so each starts from a fresh boot; slower, but run order cannot affect results or heap figures              |
| `-y, --yes`             | Skip confirmation prompt                                                                                                                        |
| `--json`                | Output as JSON                                                                                                                                  |

See [Build options](#build-options) for details on `--no-minify` and other build flags.

```sh
# Run all tests
mikro test

# Run a specific test file
mikro test 'test/smoke.test.ts'

# Copy .env and .env.test to the device, then run
mikro test --env-file .env --env-file .env.test
```

Test files import from `mikro/test`:

```ts twoslash
import {describe, test, assert} from 'mikro/test'

describe('my feature', () => {
  test('works', () => {
    assert.equal(1 + 1, 2)
  })
})
```

The environment variable `MIKRO_ENV` is automatically set to `"test"` during test runs.

::: tip
`mikro test` overwrites whatever app is currently on the device with the test manifest. The confirmation prompt exists so you don't do that by accident. Pass `-y` in CI or scripted runs when you know what you're doing.
:::

To run tests in the host simulator, use [`mikro sim test`](#mikro-sim).

## mikro profile

Report the memory a device leaves for an app to consume. This is the device counterpart to the `QuickJS baseline` line in [`mikro sim profile`](#mikro-sim-profile): what is available before any of your code costs anything.

```sh
mikro profile
```

```
  esp32c6 free RAM at boot: js 218KB   system 252.4KB
```

There are two ceilings, and either one can be the first you hit:

- **js**: the JS budget left before `mem_limit` throws `InternalError: out of memory`. This is the figure the firmware boot banner prints.
- **system**: the free chip heap that native allocations draw on (TLS records, WiFi buffers, drivers).

QuickJS allocates out of the system heap, so JS growth is capped by whichever is smaller. Both are stored as `boot` in `__heap_snapshots__/<chip>.json`, the same file [`mikro test`](#mikro-test) writes per-test figures to. A test run reads the same handshake and records them, so the usual way to keep the figures current is to run the suite. This command reports them on demand and writes only with `--write`.

They track the firmware and the project's runtime configuration rather than app code, so they move when sdkconfig, native modules, or the ESP-IDF version move. They also move when [`memReserved`](/config#memreserved) changes, since `mem_limit` is derived as free heap minus that reserve. `memReserved` moves **js** one-for-one and leaves **system** untouched, which is what tells a reserve change apart from a real firmware regression.

The device reports both in the ready handshake, captured at boot before it evaluated your app, so a normal run only connects and reads. There is one exception: when the device booted with a different `memReserved` than the project config, the reading would describe the old reserve, so the command offers to deploy the project first. Accepting replaces the app on the device with a production build.

| Option                  | Description                                                     |
| ----------------------- | --------------------------------------------------------------- |
| `-p, --port PORT`       | Serial port (auto-detected if omitted)                          |
| `--write`               | Record this run's reading as the committed boot snapshot        |
| `--heap-tolerance SIZE` | Drift below which the snapshot is neither flagged nor rewritten |
| `--json`                | Output as JSON                                                  |

When a reading shows less free memory than the stored figure, the command reports a regression and exits non-zero; more free memory is reported as an improvement worth recording. A move in either ceiling counts, and `--write` records both.

::: tip
Firmware predating this handshake field does not report the figures, and the command says so. Rebuild and flash to get them.
:::

## mikro env

Manage environment variables stored on the device. Variables persist across reboots and are accessible via [`mikro/env`](/api/env) or `import.meta.env` in your code.

### mikro env list

List all environment variables on the device.

```sh
mikro env list
```

| Option            | Description                            |
| ----------------- | -------------------------------------- |
| `-p, --port PORT` | Serial port (auto-detected if omitted) |
| `--json`          | Output as JSON                         |

### mikro env set

Set an environment variable on the device.

```sh
mikro env set KEY [VALUE]
```

| Option            | Description                                                                                                 |
| ----------------- | ----------------------------------------------------------------------------------------------------------- |
| `KEY`             | Variable name (max 15 characters)                                                                           |
| `VALUE`           | Variable value. Allowed only with `--no-secret`. Without it, omit `VALUE` and the CLI prompts you for it    |
| `--no-secret`     | Pass `VALUE` as an argument and store it as non-secret (visible in `env list`). Requires a `VALUE` argument |
| `-p, --port PORT` | Serial port (auto-detected if omitted)                                                                      |
| `--json`          | Output as JSON                                                                                              |

Secrets are entered through a hidden prompt so they do not appear in shell history or `ps` output. Plain values can be passed inline with `--no-secret`.

```sh
# Secret: prompts for value (hidden input)
mikro env set API_KEY

# Non-secret: pass VALUE inline
mikro env set WIFI_SSID MyNetwork --no-secret
```

You can also mark `.env` entries non-secret with a `# @no-secret` comment line above them.

### mikro env delete

Delete an environment variable from the device.

```sh
mikro env delete KEY
```

| Option            | Description                            |
| ----------------- | -------------------------------------- |
| `KEY`             | Variable name to delete                |
| `-p, --port PORT` | Serial port (auto-detected if omitted) |
| `--json`          | Output as JSON                         |

### mikro env ui

Open an interactive terminal UI to view, edit, and delete environment variables on the connected device.

```sh
mikro env ui
```

| Option            | Description                            |
| ----------------- | -------------------------------------- |
| `-p, --port PORT` | Serial port (auto-detected if omitted) |

## mikro ota

Pack, push, and release app builds for over-the-air updates, and enroll devices with an update registry. See the [OTA guide](/ota).

Which registry to use lives in `.mikro/registry.json` (project) or `~/.mikro/registry.json` (user), as `{"url": …, "token": …}`; `push`, `release`, and `enroll` read it so none need flags once it is set. Precedence: flags, then `MIKRO_OTA_TOKEN`, then the project file, then the user file.

### mikro ota setup

Configure which update registry to use and write it to `.mikro/registry.json`. Prompts for the registry url (checked for reachability), then obtains the token: registries that support browser login print a one-time code and offer to open the approval page (press Enter, or open the url yourself), then wait for the exchange. The CLI sends your project's app name so the registry can offer a token scoped to it. Other registries fall back to a hidden token prompt. Re-run it any time the registry moves or the token rotates; existing values are offered as defaults.

The browser is only opened from an interactive local terminal, since someone has to press Enter. Over ssh, in agent mode, or with stdin redirected, setup prints the url and the code and waits for you to approve from wherever your browser is.

```sh
mikro ota setup
```

| Option           | Description                                                            |
| ---------------- | ---------------------------------------------------------------------- |
| `--registry URL` | Registry base URL (skips the url prompt)                               |
| `--token TOKEN`  | Registry token (with `--registry`, setup runs without prompts)         |
| `--user`         | Write `~/.mikro/registry.json` (all projects) instead of the project's |
| `--force`        | Accept a url that does not identify itself as a Mikro.js registry      |

### mikro ota pack

Build the current project to bytecode and pack it into a deployable OTA build: a `.tgz` with a manifest recording the app name, the firmware version it requires, and the bytecode version it targets. An app that declares a [config schema](/ota#device-config) gets it recorded there too, alongside the defaults it materializes: the registry validates config against the schema, and the device reads the defaults.

```sh
mikro ota pack
```

| Option             | Description                                                            |
| ------------------ | ---------------------------------------------------------------------- |
| `--out FILE`       | Output path for the build (default: `./app-<version>.tgz`)             |
| `--snapshot`       | Derive a unique version so iteration needs no version bump (see below) |
| `--no-minify`      | Skip minification                                                      |
| `--loglevel LEVEL` | Log level: `none`, `error`, `warn`, `info`, `debug`                    |

See [Build options](#build-options) for details on `--no-minify`, `--minifier`, and other build flags.

### mikro ota push

Build, pack, and upload a build to your OTA registry. Without `--tarball`, the current project is built and packed first (same as `mikro ota pack`). By default the build is uploaded but not served to any device; pass `--release CHANNEL` to also point a channel at it (see [Release channels](/ota#release-channels)).

```sh
mikro ota push
```

| Option              | Description                                                            |
| ------------------- | ---------------------------------------------------------------------- |
| `--registry URL`    | Registry origin (default: `.mikro/registry.json`)                      |
| `--tarball FILE`    | Push a pre-packed `.tgz` instead of building                           |
| `--release CHANNEL` | Also release the build to this channel (default: not served)           |
| `--token TOKEN`     | Registry auth token (default: `MIKRO_OTA_TOKEN` env var)               |
| `--note TEXT`       | Free-text note stored with the build (for example what changed)        |
| `--create`          | Create the app on first push instead of failing on an unknown app      |
| `--snapshot`        | Derive a unique version so iteration needs no version bump (see below) |

See [Build options](#build-options) for details on `--no-minify`, `--loglevel`, and other build flags.

A registry stores each `(app, version, firmware range)` build once, so re-pushing changed bytes without bumping `package.json` fails (re-pushing the same bytes is an idempotent success, so a CI retry is safe). `--snapshot` sidesteps that during development by appending the UTC build time to the version as a semver prerelease (`1.2.3-snapshot.20260723T003205Z`). Snapshot versions therefore sort in build order under semver, so listed or sorted versions read chronologically; which build a device installs is decided by checksum, not by version order. Every push creates a new version, including a re-push of the same commit; which commit a build came from is recorded separately, in the build's source fields. With `--tarball`, pack with `--snapshot` instead; the version is fixed once a build is packed.

### mikro ota release

Point a channel at a build that is already on the registry. Uploading (`push`) and releasing are separate steps: `release` moves the channel pointer only, it uploads nothing. Use it to graduate a proven build to a wider channel (`mikro ota release 1.2.3 main`) or to roll a channel back to an earlier version. See [Release channels](/ota#release-channels).

```sh
mikro ota release <version> <channel>
```

| Option           | Description                                                   |
| ---------------- | ------------------------------------------------------------- |
| `VERSION`        | Version of an already-published build to serve                |
| `CHANNEL`        | Channel to point at that build (for example `beta` or `main`) |
| `--registry URL` | Registry origin (default: `.mikro/registry.json`)             |
| `--token TOKEN`  | Registry auth token (default: `MIKRO_OTA_TOKEN` env var)      |
| `--json`         | Output as JSON                                                |

### mikro ota enroll

Enroll the connected device with an update registry: reads the device's hardware id, registers it, and writes the registry url and the returned update key to the device's system store, where deploys never touch them. See [Enrolling devices](/ota#enrolling-devices).

```sh
mikro ota enroll
```

| Option                | Description                                                                           |
| --------------------- | ------------------------------------------------------------------------------------- |
| `--registry URL`      | Registry origin (default: `.mikro/registry.json`)                                     |
| `--token TOKEN`       | Registry API token (default: `MIKRO_OTA_TOKEN` env var)                               |
| `--name NAME`         | Display name stored with the device in the registry                                   |
| `--channel CHANNEL`   | Release channel to enroll the device on (default: `main`)                             |
| `--re-enroll`         | Rotate the update key when the device is already enrolled (the old one stops working) |
| `--update-key SECRET` | Write an externally issued update key to the device; the registry is not contacted    |
| `-p, --port PORT`     | Serial port (auto-detected if omitted)                                                |
| `--json`              | Output as JSON                                                                        |

## mikro clean

Remove the deployed app from the device. The device restarts and boots into the REPL with no app.

```sh
mikro clean
```

| Option            | Description                                                                                                     |
| ----------------- | --------------------------------------------------------------------------------------------------------------- |
| `-p, --port PORT` | Serial port (auto-detected if omitted)                                                                          |
| `--full`          | Remove all files and environment variables, not just the deployed app                                           |
| `--recover`       | Reset into safe mode before cleaning. See [Troubleshooting](/troubleshooting#recovering-a-crash-looping-device) |
| `-y, --yes`       | Skip confirmation prompt                                                                                        |

To clean simulator state, use [`mikro sim clean`](#mikro-sim) or [`mikro sim reset`](#mikro-sim).

With `--full`, all user-created files and environment variables are also removed. This requires confirmation (skip with `-y`).

## mikro erase

Erase all flash on the device, performing a full factory reset. On an RP2350 board, `mikro erase` runs `picotool erase`, so picotool must be installed.

::: danger Data loss
Back up any data you need before you run `mikro erase`. This command erases the firmware, your app, environment variables, and all stored files. After erasing, run `mikro flash` and deploy your app again. On an RP2350 board, `mikro flash` asks which board to flash unless `--board <board>` or `mikro.config.ts` sets it.
:::

```sh
mikro erase
```

| Option            | Description                                                            |
| ----------------- | ---------------------------------------------------------------------- |
| `-p, --port PORT` | Serial port path (auto-detected if omitted; accepts device paths only) |
| `--baud BAUD`     | Baud rate for erasing with esptool (default: `460800`; ESP32 only)     |
| `-y, --yes`       | Skip confirmation prompt                                               |

## mikro shell

Set up a `mikro` command for the shell, with tab completion. After that, `mikro dev` works without `pnpm`, `npx`, `yarn` or `bunx` before it, and runs the current project's own `mikro`.

### mikro shell install

Install or update the `mikro` command: a small script, the shell helper, at `~/.local/bin/mikro`. Run it once, from any project.

::: code-group

```sh [pnpm]
pnpm mikro shell install
```

```sh [npm]
npx mikro shell install
```

```sh [yarn]
yarn mikro shell install
```

```sh [bun]
bunx mikro shell install
```

:::

Then add this line to the shell's startup file. The command prints the line when it is missing. It turns on [shell completion](#shell-completion) and puts `~/.local/bin` on the `PATH`:

::: code-group

```sh [zsh]
# ~/.zshrc
eval "$(mikro shell init zsh)"
```

```sh [bash]
# ~/.bashrc, or ~/.bash_profile on macOS
eval "$(mikro shell init bash)"
```

```sh [fish]
# ~/.config/fish/config.fish
mikro shell init fish | source
```

:::

To remove the shell helper, delete `~/.local/bin/mikro` and remove the line from the startup file.

#### Outside a project

Outside a project, `mikro` runs these commands through `npx`:

`ls`, `console`, `name`, `matter`, `env`, `erase`, `clean`, `flash`, `docs`, `home`, `help` and `version`.

Every other command needs a project. With a global install (`npm install -g mikro`), the global `mikro` runs these commands in place of `npx`. Inside a project, a global `mikro` runs the project's own `mikro`.

### mikro shell dismiss

Turn off the tip about `mikro shell install`, which `mikro` shows from time to time until the shell helper is installed.

### mikro shell init

Print what the shell runs at startup: `~/.local/bin` on the `PATH`, and completion.

```sh
mikro shell init <bash|zsh|fish>
```

## mikro sim

Run your code in the host simulator instead of on a real device. The simulator boots the same QuickJS runtime as a board would, talks the same protocol, and persists files and environment variables under `.mikro/sim-fs/` and `.mikro/nvs.json`.

Only one sim process can run at a time per project. Long-lived commands (`sim dev`, `sim repl`) kill any predecessor on start. One-shot commands (`sim deploy`, `sim test`, `sim env`, `sim profile`, `sim clean`, `sim reset`) refuse to run while a sim is already alive.

Hardware builtins are stubbed; see [Host simulator](/developing-for-microcontrollers#host-simulator) for details. Override the stubs by writing your own `sim/<builtin>.stub.ts` files (use `mikro sim scaffold` to generate starting points). Simulator memory and filesystem limits are configured in [`mikro.config.ts`](/config#sim).

### mikro sim dev

Watch + build + deploy + REPL against the simulator. The sim equivalent of `mikro dev`.

```sh
mikro sim dev [ENTRY]
```

| Option             | Description                                                                                                       |
| ------------------ | ----------------------------------------------------------------------------------------------------------------- |
| `ENTRY`            | Entry file (default: `main` field in `package.json`)                                                              |
| `--env-file FILE`  | Read this file instead of the project's own; can be repeated. See [precedence](/environment-variables#precedence) |
| `--force-deploy`   | Force full deploy, ignoring cached checksums                                                                      |
| `--no-watch`       | Deploy once and stay attached without watching for file changes                                                   |
| `--no-hooks`       | Skip `mikro.predeploy` hooks from `package.json`                                                                  |
| `--no-minify`      | Skip minification                                                                                                 |
| `--no-bytecode`    | Skip bytecode compilation                                                                                         |
| `--loglevel LEVEL` | Log level: `none`, `error`, `warn`, `info`, `debug`. Default: `debug`                                             |

### mikro sim deploy

One-shot build + deploy to the simulator (no watch). The sim equivalent of `mikro deploy`.

```sh
mikro sim deploy [ENTRY]
```

| Option            | Description                                                                                                       |
| ----------------- | ----------------------------------------------------------------------------------------------------------------- |
| `ENTRY`           | Entry file (default: `main` field in `package.json`)                                                              |
| `--env-file FILE` | Read this file instead of the project's own; can be repeated. See [precedence](/environment-variables#precedence) |
| `-e, --erase`     | Erase current app before uploading                                                                                |
| `--no-restart`    | Do not restart sim after deploy                                                                                   |
| `--no-minify`     | Skip minification                                                                                                 |
| `--no-bytecode`   | Skip bytecode compilation                                                                                         |
| `--json`          | Output as JSON                                                                                                    |

### mikro sim repl

Open an interactive REPL session on a fresh sim process. The sim equivalent of `mikro console`.

```sh
mikro sim repl
```

### mikro sim test

Discover and run `*.test.ts` files in the simulator. The sim equivalent of `mikro test`.

```sh
mikro sim test [PATH_OR_PATTERN...]
```

| Option                  | Description                                                                                                       |
| ----------------------- | ----------------------------------------------------------------------------------------------------------------- |
| `PATH_OR_PATTERN...`    | One or more test file paths or glob patterns (default: `**/*.test.ts`)                                            |
| `--env-file FILE`       | Read this file instead of the project's own; can be repeated. See [precedence](/environment-variables#precedence) |
| `--no-minify`           | Skip minification                                                                                                 |
| `--no-bytecode`         | Skip bytecode compilation                                                                                         |
| `-t, --timeout MS`      | Per-file timeout in ms (default: `60000`)                                                                         |
| `-u, --update-heap`     | Overwrite committed heap snapshots with this run's measurements                                                   |
| `--heap-tolerance SIZE` | Heap drift below which a snapshot is neither flagged nor rewritten                                                |
| `--diagnostics`         | Show per-test heap progress and supervisor announcements                                                          |
| `--json`                | Output as JSON                                                                                                    |

### mikro sim env

Manage simulator environment variables. The sim equivalent of `mikro env`. Each subcommand accepts `--json`.

```sh
mikro sim env list [--json]
mikro sim env get KEY [--json]
mikro sim env set KEY [VALUE] [--no-secret] [--json]
mikro sim env delete KEY [--json]
```

### mikro sim clean

Remove the deployed app from the simulator, leaving environment variables intact.

```sh
mikro sim clean
```

### mikro sim reset

Erase the entire simulator state: filesystem and environment variables.

```sh
mikro sim reset [-y]
```

| Option      | Description              |
| ----------- | ------------------------ |
| `-y, --yes` | Skip confirmation prompt |

### mikro sim profile

Run your app in the simulator and report per-module QuickJS heap usage, so you can see which imports are fat and which are cheap before deploying. Useful for debugging `InternalError: out of memory` failures where the cold-start module load is the suspect.

```sh
mikro sim profile [ENTRY]
```

| Option                 | Description                                                                                                       |
| ---------------------- | ----------------------------------------------------------------------------------------------------------------- |
| `ENTRY`                | Entry file (default: `main` field in `package.json`)                                                              |
| `--mem-limit BYTES`    | QuickJS heap ceiling for the profile run (default: `32M`)                                                         |
| `--memory-budget KB`   | Highlight rows against an explicit budget in KB                                                                   |
| `--chip NAME`          | Preset budget for a chip (for example `esp32c6` or `esp32s3`)                                                     |
| `--top N`              | Show only the N largest modules                                                                                   |
| `--sort KEY`           | Sort by `size` (default) or `order` (load order)                                                                  |
| `--min-bytes N`        | Hide modules smaller than N bytes                                                                                 |
| `--include-native`     | Include `native:*` runtime modules (excluded by default)                                                          |
| `--include-builtins`   | Include `mikro/*` built-in modules (excluded by default)                                                          |
| `--only-native`        | Show only `native:*` modules                                                                                      |
| `--only-builtins`      | Show only `mikro/*` built-ins                                                                                     |
| `--json`               | Output as JSON                                                                                                    |
| `--bundle`             | Bundle user code into a single module via esbuild                                                                 |
| `--no-bundle`          | Disable bundling                                                                                                  |
| `--no-minify`          | Skip minification                                                                                                 |
| `--minifier MINIFIER`  | Minifier to use: `esbuild` (default), `terser`, or `swc`                                                          |
| `--minify-level LEVEL` | Minification aggressiveness: `default` or `max`                                                                   |
| `--env-file FILE`      | Read this file instead of the project's own; can be repeated. See [precedence](/environment-variables#precedence) |

By default, `native:*` runtime modules and `mikro/*` built-ins are hidden so you see only your own code's heap cost. Use `--include-native` / `--include-builtins` to add them back, or `--only-native` / `--only-builtins` for a focused view of just those categories.

The `--mem-limit` is intentionally high (default `32M`) so the measurement run doesn't OOM. The profile output shows whether the app fits in the actual device budget.

### mikro sim scaffold

Generate starting `sim/<builtin>.stub.ts` files in the project's `sim/` directory. Use `--overwrite` to replace existing stubs.

```sh
mikro sim scaffold [--overwrite]
```

## mikro docs

Open the Mikro.js documentation in your default browser.

```sh
mikro docs
```

## mikro home

Open the Mikro.js website in your default browser.

```sh
mikro home
```

## Build options {#build-options}

Commands that build your code (`dev`, `deploy`, `build`, `test`, `ota pack`, `ota push`, and their `sim` equivalents) share most of these options (exceptions noted below):

- `--no-minify` disables minification. The output is larger, but stack traces are easier to read.
- `--minifier MINIFIER` selects the minifier: `esbuild` (default), `terser`, or `swc`. Can also be set via [`build.minifier`](/config#buildminifier).
- `--minify-level LEVEL` sets minification aggressiveness: `default` or `max`. Can also be set via [`build.minifyLevel`](/config#buildminifylevel).
- `--no-bytecode` skips compiling JavaScript to QuickJS bytecode. The device parses JavaScript source at runtime, which uses more memory and starts slower. Supported on `dev`, `build`, `test`, `sim dev`, `sim deploy`, and `sim test` (not on `deploy`, `ota pack`, `ota push`, or `sim profile`).
- `--loglevel LEVEL` sets the build-time log level (`debug` > `info` > `warn` > `error` > `none`). Console calls below the threshold are removed by the minifier. Supported on `dev`, `deploy`, `build`, `ota pack`, `ota push`, and `sim dev` (not on `test`, `sim test`, `sim deploy`, or `sim profile`). Defaults to `info` for `deploy`, `build`, `ota pack`, and `ota push`, and `debug` for `dev` and `sim dev`, unless [`build.logLevel`](/config#buildloglevel) is set.

## Shell completion

Pressing <kbd>Tab</kbd> completes subcommands, flags, file paths, and, for `-p` / `--port`, connected serial devices. Run [`mikro shell install`](#mikro-shell-install), add the printed line to your shell's startup file, and open a new terminal:

```sh
mikro <TAB>              # → dev, deploy, env, build, flash, ...
mikro dev --<TAB>        # → --port, --env-file, --no-minify, ...
mikro dev --port <TAB>   # → live serial devices on your machine
```

Completion asks the current project's `mikro` for the suggestions, so each project completes the commands and flags of its own version. It works inside a project, or anywhere with a [global install](#outside-a-project), and only when `mikro` is the first word on the command line. It does not work through `pnpm mikro`, `npx mikro`, `yarn mikro` or `bunx mikro`.
