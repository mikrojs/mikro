---
title: Developing for Microcontrollers
description: Practical tips for writing TypeScript on ESP32
---

# Developing for Microcontrollers

Writing TypeScript for an ESP32 is different from writing it for Node.js or a browser. This page covers the constraints you'll encounter and how to work within them.

## Memory

The chips Mikro.js targets have 384-520 KB of internal SRAM, all of it shared between WiFi/BLE stacks, the QuickJS runtime, your app, and any loaded modules. How much you have free after boot depends on the chip and which radios are active. Measure your own board with `/mem` rather than budgeting from the chip's datasheet total. Some boards include PSRAM (2-8 MB of external RAM), which lets larger apps allocate beyond the SRAM budget.

### Check your usage

Run `/mem` in the REPL to see the current usage:

```
Available: 239.3 KB

Usage:
  QuickJS:  78.4 / 317.7 KB used   (25%)
  System:  118.4 / 362.9 KB used   (33%, peak 33%)
  Reserved: 8.0 KB (memReserved for native subsystems)
```

**Available** is what's left to use. **System peak** is the highest usage seen since boot.

### What uses memory

| What                          | Typical cost                            |
| ----------------------------- | --------------------------------------- |
| Runtime startup               | ~75-80 KB (fixed)                       |
| Each imported module          | ~1 KB+ per module, more for larger ones |
| WiFi connection               | ~35 KB while the radio is up            |
| HTTP request                  | ~20-25 KB during the request            |
| HTTPS request (TLS handshake) | ~25-40 KB during the handshake, on top  |
| Your app code                 | Proportional to size                    |

WiFi + HTTPS is the biggest consumer. A simple blinky uses almost nothing, but a WiFi app doing HTTPS can leave you with only ~100KB free. The request and handshake costs are transient: they come back once the response is read, so the numbers to add up are the WiFi steady cost plus the largest burst your app produces.

### Practical tips

- Connect to WiFi once and stay connected instead of reconnecting per request.
- When RAM is scarce, use plain HTTP for local endpoints. TLS uses up to ~40 KB during each handshake.
- If your app does not use BLE, flash the image without BLE: [`mikro flash --features no-ble`](/cli#mikro-flash). On an ESP32-C6, this frees about 26 KB of RAM for JavaScript because the BLE stack reserves RAM at boot even when unused.
- If your app uses neither BLE nor WiFi (for example, it networks over a cellular modem), run [`mikro flash --features min`](/cli#mikro-flash). On an ESP32-C6, this frees about 105 KB of RAM compared to the full image: about 57 KB from the radios plus a smaller default [`memReserved`](#configuring-memreserved).
- Concatenating strings in a loop allocates a new string on every iteration. Push strings to an array and call `.join()` once.
- Load modules only when needed with dynamic `import()`:

```ts
if (sensorConnected) {
  const {readSensor} = await import('./sensor.ts')
  readSensor()
}
```

### Unload modules you're done with

Some apps run in distinct phases: sense, then send, then sleep. Each one pulls in code you won't need again, and you can free that memory once the phase is over.

Wrap the phase in `withUnload()`: it loads the module, runs your callback with it, then unloads it and reclaims its memory:

```ts twoslash
// @filename: phases/modem.ts
export function runPhase(input: unknown) {
  return {ok: true}
}
// @filename: app.ts
import {withUnload} from 'mikro/module'
declare const input: unknown
// ---cut---
const status = await withUnload(import('./phases/modem.ts'), (modem) => modem.runPhase(input))
// The modem phase is unloaded and its heap reclaimed by the time
// this resolves.
```

Inside the callback you use the module exactly as you normally would: `modem.runPhase(...)`, destructuring, and so on. When the callback finishes (or throws), the module is unloaded, along with any transitive dependency whose only importer was this module.

In practice this can free tens of KB. One modem phase of seven modules freed about 66 KB.

A few things to keep in mind:

- Non-standard module behavior: standard JavaScript modules evaluate once and stay loaded for the life of the program; nothing in the language unloads them. `withUnload()` evicts the module from the loader cache, so a later `import` re-evaluates it from scratch. Avoid it on modules that run one-time setup or hold singleton state assuming a single evaluation.
- Don't return the module's exports from the callback. Whatever the callback returns outlives the module, so returning one of its functions (or an object holding one) keeps the whole phase alive and frees little or nothing. Return plain values (numbers, strings, simple objects), or nothing.
- A module stays loaded if something else still imports it. Only modules whose last importer was the disposed phase are unloaded; a shared module that another live part of your app imports is left intact.
- Built-in modules can't be unloaded. If the import resolves to a `mikro/*` or `native:*` module, `withUnload()` throws.
- It pays off for large phases. Unloading one or two small modules barely helps; the win comes when a phase loads a big tree of code you're done with.

If none of this applies, use normal dynamic imports. The runtime frees values automatically when they go out of scope. `withUnload()` is for memory-tight apps that work in phases.

### Configuring `memReserved`

The runtime reserves part of the heap for native subsystems (WiFi, TLS, drivers). You can tune this in `mikro.config.ts`:

```ts twoslash
import {defineConfig} from 'mikro'

export default defineConfig({
  memReserved: 16 * 1024,
})
```

- **64 KB** (default): good for WiFi + HTTPS apps.
- **16-32 KB**: if your app doesn't use the network stack (for example a sensor logger over UART, or a BLE-only app). Firmware built without WiFi and BLE defaults to 16 KB.
- **Don't go below ~8 KB.** Native subsystems always need some room.

If JavaScript runs out of memory, the runtime throws an uncatchable `InternalError`. `try`, `catch`, and `finally` blocks are skipped, so the runtime panics, prints the stack trace, and restarts the device. If a native allocation in a Mikro.js module fails, the runtime prints which one (`[panic] out of memory (wifi state)`) and panics the same way, following your `onPanic` setting. Allocations inside ESP-IDF itself, such as WiFi and lwIP buffers, can still fail there and reset the chip with no message. A TLS handshake that runs out of memory fails only its request: `fetch` returns an error that starts with `fetch failed: out of memory connecting to`. `memReserved` keeps JavaScript from exhausting native memory first.

Two rules describe how the reserve works:

- `memReserved` is measured once against free heap at boot. It caps how much memory JavaScript can allocate, leaving room for native subsystems. It does not partition the heap, and native code is not capped by it.
- Treat `memReserved` as choosing which side runs out first, not as a hard guarantee. JavaScript hits its limit with a stack trace while native subsystems keep room to work. Large native bursts (such as a TLS handshake or WiFi reconnect) are transient, so the 64 KB default works for most network apps even though the subsystems' combined peak can exceed it.

### Finding memory issues

If you're hitting out-of-memory crashes, use [`memoryUsage()`](/api/sys#memoryusage) to narrow it down:

```ts twoslash
import {memoryUsage} from 'mikro/sys'
// ---cut---
function memCheckpoint(label: string): void {
  const m = memoryUsage()
  const freeKb = ((m.heapTotal - m.heapUsed) / 1024).toFixed(1)
  const sysMinFreeKb = (m.systemMinFree / 1024).toFixed(1)
  console.debug(`[mem] ${label}: ${freeKb} KB free (sys min-free ${sysMinFreeKb} KB)`)
}
```

Place calls before and after suspect operations. The `systemMinFree` field is especially useful: it tracks the all-time lowest free memory, catching transient spikes that have since been freed.

Once you've found the hot spot, the fix is usually one of:

- Build data incrementally, instead of holding the full result and its source in memory at once.
- Shrink the payload: fewer fields, shorter keys, less history.
- If your native subsystems don't need the full reservation, lower `memReserved`.
- Free references early by scoping variables tightly, or nulling them before the next big allocation. QuickJS is reference counted, so the memory comes back the moment the last reference drops.

## Deep sleep for battery projects

Deep sleep reduces power draw from ~80–160 mA to ~10–20 µA. The CPU resets on wake, so your program starts from the beginning.

```ts twoslash
import {deepSleep} from 'mikro/sleep'
import {rtcStorage} from 'mikro/kv/rtc'
import * as s from 'mikro/schema'

const readings = rtcStorage.createValue('readings', {
  schema: s.optional(s.number()),
})
readings.update((n) => (n ?? 0) + 1)

// Do your work (read sensor, send data, etc.)

// Sleep for 5 minutes
deepSleep({timer: 5 * 60 * 1000})
```

Use [`rtcStorage`](/api/kv) to persist state across sleep cycles. It survives deep sleep but not power loss.

## Don't block the event loop

Mikro.js runs a single-threaded event loop, like Node.js. WiFi, timers, and everything else depends on it.

- Break long computations into chunks with `await sleep(0)` to yield
- Wait for something with an event or `await sleep(10)`; `sleep(0)` returns without a delay, so a loop on it keeps the CPU busy
- Don't use tight `while(true)` loops without an `await` inside
- WiFi events are delivered through the event loop; blocking it delays reconnection handling

## Filesystem

On device, the filesystem uses [LittleFS](https://github.com/littlefs-project/littlefs) on a flash partition. Files persist across reboots and deep sleep.

[`storageUsage()`](/api/sys#storageusage) reports how much space the filesystem has on your device. The size comes from the firmware's partition table and the module's flash. The generic firmware for each chip is built for 4 MB of flash, which gives the filesystem 1472 KB. On a module with more flash, `mikro flash` gives the filesystem the rest of it, up to 16 MB of flash: 5568 KB on an 8 MB module and 13760 KB on a 16 MB one.

Flashing firmware with a smaller partition table afterwards, such as a custom build laid out for 4 MB, shrinks the filesystem and erases the files on it. `mikro flash` refuses to do that unless you pass `--force`. See [Use a bigger flash chip](/develop/custom-firmware#use-a-bigger-flash-chip).

Flash memory has limited write cycles (~100,000 per sector), so avoid writing on every loop iteration. Buffer data in RAM and write periodically, or use [`rtcStorage`](/api/kv) for smaller, frequently changing values.

## Error handling matters more

On a server, an unhandled exception crashes the process and a supervisor restarts it. On a microcontroller, an unhandled exception can leave your device stuck, potentially miles from anyone who can reset it.

This is why Mikro.js uses [typed Results](/error-handling) instead of exceptions. Every expected failure is visible in the type signature.

```ts twoslash
import {wifi} from 'mikro/wifi'
declare const ssid: string
declare const passphrase: string
// ---cut---
const result = await wifi.connect({ssid, passphrase})
if (!result.ok) {
  console.error('WiFi failed:', result.error)
  // Retry, fall back, or sleep and try later
}
```

For truly unrecoverable errors (missing config, hardware failure at boot), use `.orPanic()`. The runtime always restarts the device after an uncaught exception so apps in the field can self-heal; tune the grace window and recovery behavior via [`onPanic`](/config#onpanic).

## Host simulator

`mikro sim dev` runs your code on your computer. It goes through the same build pipeline as device mode and reloads on file changes.

Hardware-dependent builtins (WiFi, HTTP, GPIO, I2C, SPI, sleep) are stubbed. When your code first uses one, the simulator creates a default stub file in your project's `sim/` directory that you can customize:

```
my-project/
  app/main.ts
  sim/
    wifi.stub.ts     <- auto-created when your code uses WiFi
    gpio.stub.ts     <- auto-created when your code uses GPIO
  package.json
```

Each stub is a module with the same exports as the module it replaces, typed with the builtin's interface (`SimWifi`, `SimGpio`, `SimI2c`, and the rest from `mikro/sim`). The scaffolded stub implements every export with a sensible default; edit the parts you care about. For example, to log LED writes:

```ts twoslash
// sim/gpio.stub.ts
import {ok} from 'mikro/result'
import type {SimGpio} from 'mikro/sim'

export const DigitalOut: SimGpio['DigitalOut'] = (gpio) => {
  let released = false
  return ok({
    gpio,
    write(level: 0 | 1) {
      if (!released) console.log('[sim] GPIO %d:', gpio, level)
    },
    end() {
      released = true
    },
  })
}

// DigitalIn and AnalogIn as scaffolded
```

Stubs run inside QuickJS, the same runtime as your app, so Node.js APIs like `fetch` and filesystem access are not available.

Builtins that work without stubs: `console`, `kv`, `nvs_kv` (in-memory storage), timers, `sys`.
