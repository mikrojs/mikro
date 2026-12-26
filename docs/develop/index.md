---
title: Development Guide
description: Contribute drivers, board packages, and firmware to Mikro.js
---

# Development Guide

This section covers building Mikro.js firmware from source, writing drivers for sensors and peripherals, shipping C/C++ with a package as a native module, and describing development boards as board packages.

## What you can contribute

- **Drivers**: code for a sensor, display, motor controller or other peripheral. A driver is JavaScript on the core APIs, or a native module when it needs C or C++.
- **Native modules**: C/C++ that a package ships, compiled into the firmware and imported by its package specifier.
- **Board packages**: prebuilt firmware for a development board, and optionally the board's pin names and drivers wired to its pins.
- **Core runtime**: Bug fixes, performance improvements, and new platform APIs in `packages/@mikrojs/native/`.

## Prerequisites

- [Node.js](https://nodejs.org/) >= 24
- [pnpm](https://pnpm.io/) (the version pinned in `package.json`)
- [direnv](https://direnv.net/) (loads the repo's `.envrc`, so the `mikro` CLI runs from source)
- [CMake](https://cmake.org/) and a C++23 compiler (for the host build and its tests)

Building firmware needs more tools, which depend on the chip. See [Setting up a port](#setting-up-a-port).

## Getting the source

```sh
git clone https://github.com/mikrojs/mikro.git
cd mikro
pnpm install
```

This installs all workspace dependencies, checks out the QuickJS and nanocbor submodules and applies the Mikro.js patches to QuickJS. The first CMake or firmware build compiles the `qjsc` bytecode compiler.

## Setting up a port

The host build and `pn check` need no firmware tools. To build firmware, set up the port you work on. You also need a board and a USB cable to test on a device.

**ESP32**: install the [ESP-IDF prerequisites](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/linux-macos-setup.html) for your platform and [EIM](https://docs.espressif.com/projects/idf-im-ui/en/latest/), then ESP-IDF:

```sh
eim install -i v6.1 -t all -n true
```

[Building from Source](./building-firmware) covers the build.

**RP2350** (experimental): run this at the repository root. It checks out the port's submodules and prints how to install the tools that are missing.

```sh
pn setup:rp2
```

The [port's README](https://github.com/mikrojs/mikro/blob/main/ports/rp2/README.md) covers the build.

## What's next

- [Custom Firmware](./custom-firmware): build and distribute custom firmware from npm packages
- [Building from Source](./building-firmware): set up ESP-IDF and build ESP32 firmware from the monorepo
- [Creating Drivers](./creating-drivers): write a driver for a peripheral in JavaScript
- [Native Modules](./native-modules): ship C/C++ with a package, compiled into the firmware
- [Creating Boards](./creating-boards): define a board package with pin maps and sdkconfig
- [Architecture](./architecture): how the build system, module registration, and bytecode pipeline work
