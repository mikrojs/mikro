---
title: sleep
description: Delays, deep sleep, light sleep, and wakeup sources
---

# sleep

```ts twoslash
import {sleep, deepSleep, lightSleep} from 'mikro/sleep'
```

Simple delays, deep sleep for battery-powered projects, and light sleep for power-saving idle periods.

## Functions

### sleep(ms)

```ts
function sleep(ms: number): Promise<void>
```

Async delay. Equivalent to `await new Promise(r => setTimeout(r, ms))` but more readable.

```ts twoslash
import {sleep} from 'mikro/sleep'

await sleep(1000) // wait 1 second
```

### deepSleep(sources)

```ts
function deepSleep(sources: DeepWakeupSources | number): never
```

Enter deep sleep until one of the configured `sources` wakes the device. The chip resets on wake, so your program restarts from the beginning. Use [`rtcStorage`](/api/kv) to persist state across deep sleep cycles.

An app that wakes, works, and sleeps again should also set an [`awake` limit](/api/watchdog#awake) in `mikro.config.ts`, so a cycle that never reaches `deepSleep` is cut off instead of draining the battery.

Pass a number as shorthand for a timer-only wakeup in milliseconds:

```ts twoslash
import {deepSleep} from 'mikro/sleep'
// ---cut---
deepSleep(60_000) // wake in 60 seconds
```

You can combine sources. The chip wakes when any of them fires:

```ts twoslash
import {deepSleep} from 'mikro/sleep'
// ---cut---
deepSleep({
  timer: 60 * 60 * 1000, // 1 hour
  ext0: {gpio: 4, level: 'low'}, // ...or a button press
})
```

### lightSleep(sources)

```ts
function lightSleep(sources: LightWakeupSources | number): void
```

Enter light sleep until one of the configured `sources` wakes the device. Execution resumes from the same point after waking; RAM is preserved.

Pass a number as shorthand for a timer-only wakeup in milliseconds:

```ts twoslash
import {lightSleep} from 'mikro/sleep'
// ---cut---
lightSleep(5000) // wake in 5 seconds
```

Panics if the chip refuses to sleep. This is unrecoverable in practice and indicates a programming error: no wakeup source configured, a GPIO wakeup already in its trigger state, or a peripheral that's busy (mid-handshake WiFi or active SPI DMA, for example). Fix the caller rather than catching the throw.

::: info Light sleep drops the USB console
On chips with built-in USB Serial/JTAG (ESP32-C3, ESP32-C6, ESP32-S3, and others) and on the RP2350, light sleep powers down the USB peripheral. The host sees the device disconnect, and `mikro dev` (or `idf.py monitor`) is left holding a port that no longer exists. Any `console.log` after the sleep won't make it through.

The device keeps running normally; only the log stream is affected. Restart the monitor to see output again after wake.
:::

## Wakeup sources

Each function takes its own source type. Combine sources by passing multiple fields in one call — the chip wakes when any of them fires. Calling `deepSleep` or `lightSleep` replaces any previously-configured sources with exactly what's passed in.

```ts
type LightWakeupSources = {
  timer?: number
  gpio?: number
  level?: 'high' | 'low'
}

type DeepWakeupSources = {
  timer?: number
  ext0?: {gpio: RtcGpio; level: 'high' | 'low'}
  ext1?: {gpios: RtcGpio[]; mode: 'any-low' | 'any-high'}
}

type RtcGpio = number
```

The two sleep modes have different wake-source paths in ESP-IDF — `gpio` only fires during light sleep, and `ext0`/`ext1` only fire during deep sleep — so the API surfaces them separately.

### `timer`

Milliseconds until wake. Fractional values are allowed, so `0.01` is 10 µs. Works in both deep and light sleep.

### `gpio` (light sleep)

Wake when the GPIO numbered `gpio` reaches `level`. Any GPIO works, and only one can wake the chip. `level` is required when `gpio` is set.

### `ext0` (deep sleep)

Wake when an RTC-capable GPIO reaches `level`. **ESP32, ESP32-S2, ESP32-S3 and RP2350 only** — throws on ESP32-C3, ESP32-C6, ESP32-H2 (use `ext1` instead).

### `ext1` (deep sleep)

Wake as soon as any of the RTC-capable `gpios` matches `mode`: `'any-low'` fires when one pin goes low, and `'any-high'` fires when one pin goes high.

On the original ESP32, the EXT1 hardware cannot wake on `'any-low'` with more than one pin (it requires all selected pins to be low). Multi-pin `{mode: 'any-low'}` throws on the original ESP32; single-pin works, and `'any-high'` works with any number of pins. Newer chips (ESP32-C5, ESP32-C6, ESP32-S2, ESP32-S3) support multi-pin `'any-low'`.

### `RtcGpio`

Type alias for `number` documenting that the GPIO must be RTC-capable. Set varies per chip: ESP32-C6/H2 = 0–7, ESP32-C3 = 0–5, ESP32-S2/S3 = 0–21, ESP32 = subset of 0–39, RP2350 = any GPIO. Not statically validated; non-RTC GPIOs throw at runtime.

Invalid inputs (bad `level` string, pins that don't support wakeup, capability missing on the current chip) throw. These are programmer errors; fix the call rather than catching.

## Chip capability helpers

For code that needs to target multiple ESP32 variants, gate `ext0` / `ext1` calls with these:

### canWakeFromExt0()

```ts
function canWakeFromExt0(): boolean
```

Returns `true` on chips that support EXT0 wakeup (ESP32, ESP32-S2, ESP32-S3, RP2350). `false` on ESP32-C3, ESP32-C6, ESP32-H2, and other newer variants — use `ext1` there.

### canWakeFromExt1()

```ts
function canWakeFromExt1(): boolean
```

Returns `true` on every chip mikrojs targets except ESP32-C3. ESP32-C3 has neither EXT0 nor EXT1; deep-sleep wake on ESP32-C3 is timer-only.

## RP2350

On the Raspberry Pi Pico 2 and Pico 2 W:

- Deep sleep powers the chip's core off and keeps the part of RAM that holds [`rtcStorage`](/api/kv). It wakes on the timer, in whole milliseconds, or on up to four GPIO pins across `ext0` and `ext1`; `'any-low'` works with several pins. The WiFi chip powers off.
- `deepSleep` throws when a wake pin is already at its wake level, or while a debugger is attached, since either would wake the chip at once.
- Light sleep runs the chip from its 12 MHz crystal with the PLLs off until the timer or the GPIO level wakes it, then restores the clocks. WiFi traffic waits until it wakes.
