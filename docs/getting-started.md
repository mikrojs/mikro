---
title: Getting Started
description: Set up your first Mikro.js project and blink an LED
---

::: warning Early development
Mikro.js is in early development and is not intended for safety-critical or production use. Expect API changes and bugs. Report issues on [GitHub](https://github.com/mikrojs/mikro/issues).
:::

# Getting Started

Mikro.js is for learners, hobbyists, and developers who want to build hardware projects with TypeScript.

This guide walks you through creating a Mikro.js project, flashing firmware to a board, and deploying your first TypeScript program.

## Prerequisites

- [Node.js](https://nodejs.org/) >= 24
- [pnpm](https://pnpm.io/installation) recommended, but npm, yarn, and bun work too
- An ESP32 development board, a Raspberry Pi Pico 2, or a Raspberry Pi Pico 2 W
- A USB data cable matching your board's port (for example USB-C, or micro-USB for a Pico 2)

::: tip Which board to use
Any ESP32, ESP32-S3, ESP32-C5, or ESP32-C6 board works with the default setup. We recommend the [Seeed Studio XIAO ESP32C6](https://www.seeedstudio.com/Seeed-Studio-XIAO-ESP32C6-p-5884.html) as the default: it is small, costs about $5, uses USB-C, and is the primary board used to develop and test Mikro.js.

For network-heavy or memory-heavy apps, choose the [Seeed Studio XIAO ESP32C5](https://www.seeedstudio.com/Seeed-Studio-XIAO-ESP32C5-p-6609.html). Its 8 MB of PSRAM provides space for display framebuffers, audio buffers, larger HTTP payloads, and large in-memory state.

Mikro.js also supports the Raspberry Pi Pico 2 and Pico 2 W as experimental targets (the original RP2040 Pico is not supported). Choose the Pico 2 W if your app needs WiFi, BLE, or networking. See [Compatible Boards](/compatible-boards).
:::

## Create a project

::: code-group

```sh [pnpm]
pnpm create mikro
```

```sh [npm]
npm create mikro
```

```sh [yarn]
yarn create mikro
```

```sh [bun]
bun create mikro
```

:::

To run `mikro` without a package-manager prefix, install the [shell helper](/cli#mikro-shell-install) once (for example `pnpm mikro shell install` or `npx mikro shell install`).

This scaffolds a project with the following structure:

```
my-app/
├── app/
│   └── main.ts       # Your program entry point
├── package.json
└── tsconfig.json
```

::: tip Renamed from `mikrojs`
The package and CLI were renamed from `mikrojs` to `mikro` with no compatibility shim. Use the `mikro` dependency, the `mikro` command, and `mikro/`-prefixed imports (for example `import {DigitalOut} from 'mikro/gpio'`). The `@mikrojs/*` package scope is unchanged.
:::

::: details pnpm and install scripts
pnpm 11 and later block install scripts until you allow or ignore them. Three app dependencies include install scripts, but a Mikro.js app does not need them. For standalone pnpm apps, `create mikro` adds `ignoreScripts: true` to `pnpm-workspace.yaml`. If you add a dependency that needs its install script, remove that line.

Board packages and apps created inside an existing pnpm workspace do not get this file. In those projects, `pnpm install` reports "Ignored build scripts". Set `allowBuilds` for the three packages in the workspace `pnpm-workspace.yaml`:

```yaml
allowBuilds:
  '@mikrojs/quickjs': false
  '@serialport/bindings-cpp': false
  esbuild: false
```

:::

## Plug in your board

Connect your board to your computer with a USB cable.

On a Raspberry Pi Pico 2 or Pico 2 W without Mikro.js installed, start it in BOOTSEL mode. Hold the BOOTSEL button while you plug the board in, then release it. The board appears as a drive named `RP2350`.

## Flash the firmware

::: code-group

```sh [pnpm]
pnpm mikro flash
```

```sh [npm]
npx mikro flash
```

```sh [yarn]
yarn mikro flash
```

```sh [bun]
bunx mikro flash
```

:::

This writes the Mikro.js runtime firmware into the board's flash memory. The firmware is the environment your TypeScript code runs in. You only need to do this once per board (or when updating Mikro.js).

In BOOTSEL mode, the board reports only the RP2350 chip, so `mikro flash` asks which board to flash: `pico2` (Pico 2) or `pico2w` (Pico 2 W).

## Develop

Start the development loop:

::: code-group

```sh [pnpm]
pnpm mikro dev
```

```sh [npm]
npx mikro dev
```

```sh [yarn]
yarn mikro dev
```

```sh [bun]
bunx mikro dev
```

:::

This connects to your board, deploys your code, and watches for changes. Now open `app/main.ts` in your preferred code editor or IDE and write a blink program:

```ts twoslash
import {DigitalOut} from 'mikro/gpio'
import {sleep} from 'mikro/sleep'

// Built-in LED: GPIO 15 on XIAO ESP32C6, 25 on Pico 2, and 64 on Pico 2 W.
// Replace 15 with your board's LED pin.
const led = DigitalOut(15).orPanic('Failed to configure LED pin')

while (true) {
  led.write(1)
  await sleep(500)
  led.write(0)
  await sleep(500)
}
```

Every time you save, the new code is deployed to the device within seconds.

## Deploy it

When your program is ready, deploy it permanently:

::: code-group

```sh [pnpm]
pnpm mikro deploy
```

```sh [npm]
npx mikro deploy
```

```sh [yarn]
yarn mikro deploy
```

```sh [bun]
bunx mikro deploy
```

:::

This writes your program to the device flash storage. The program starts automatically after a reboot, without a computer connected.

## Next steps

- [Error Handling](/error-handling): learn how Mikro.js uses typed Results instead of exceptions
- [WiFi + Fetch example](/examples/wifi-fetch): connect to the internet and make HTTP requests
- [API Reference](/api/): explore the full API surface

Using an AI coding assistant? Point it at [llms.txt](https://mikrojs.dev/llms.txt) for an index of these docs, or [llms-full.txt](https://mikrojs.dev/llms-full.txt) for everything in a single file.
