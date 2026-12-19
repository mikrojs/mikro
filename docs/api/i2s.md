---
title: i2s
description: I2S audio input and output
---

# i2s

```ts twoslash
import {I2s} from 'mikro/i2s'
```

Stream audio over I2S: drive an amp/DAC (MAX98357A, UDA1334, PCM5102) or read an I2S/PDM microphone (SPH0645, ICS-43434, INMP441). Samples cross the boundary as typed arrays; output is an async queued `write()`, input is a blocking bulk `capture()` tuned for streaming.

## Usage

Capture ~100 ms from a mic and print a level reading:

```ts twoslash
import {I2s} from 'mikro/i2s'

const mic = I2s(0, {
  bclk: 4,
  ws: 5,
  din: 6,
  sampleRate: 16000,
  bitsPerSample: 32,
  channels: 'mono',
}).orPanic('I2S init failed')

const frame = mic.capture(1600).orPanic('capture failed')
let peak = 0
for (const sample of frame) {
  const mag = Math.abs(sample)
  if (mag > peak) peak = mag
}
console.log('peak: %d', peak)

mic.end()
```

## Functions

### I2s(port, options)

```ts
function I2s(port: number, options: I2sStdTxRxOptions): Result<I2s & I2sTx & I2sRx, I2sError>
function I2s(port: number, options: I2sStdTxOptions): Result<I2s & I2sTx, I2sError>
function I2s(port: number, options: I2sStdRxOptions): Result<I2s & I2sRx, I2sError>
function I2s(port: number, options: I2sPdmRxOptions): Result<I2s & I2sRx, I2sError>
```

Claims the pins, allocates the I2S channels, starts the DMA and returns a [`Result`](/api/result) with the handle. The clock pins and `dout` must be able to drive a signal, or you get `InvalidGpio`. If another handle, a peripheral, the console, the flash or the PSRAM holds a pin, you get `GpioInUse`. A port, sample rate or DMA size out of range returns `InvalidParam`.

The DMA buffers hold `dmaFrames × dmaBuffers` frames in internal RAM, 4 bytes each for 32-bit mono, so 960 × 24 takes 90 KB. On the Matter image, call [`matter.start()`](/api/matter#matter-start) before `I2s()`: Matter's BLE needs internal RAM too, until it shuts down.

Direction is inferred from the pins you provide. The available methods depend on direction:

- **`dout` provided**: `write()` available (transmit).
- **`din` provided**: `capture()` available (receive).
- **both**: full-duplex (`write()` and `capture()`). TX and RX share one BCLK/WS clock.

**Parameters:**

- `port`: I2S controller number (0 on most chips; 0 or 1 on the S3, the classic ESP32 and the RP2350).
- `options`: see below.

### Standard mode (`mode: 'std'`, default)

| Option          | Type                 | Required | Description                                         |
| --------------- | -------------------- | -------- | --------------------------------------------------- |
| `sampleRate`    | `number`             | yes      | Sample rate in Hz (for example 16000 or 44100)      |
| `bitsPerSample` | `16 \| 32`           | no       | Bits per sample (default 16)                        |
| `channels`      | `'mono' \| 'stereo'` | no       | Slot mode (default `'stereo'`)                      |
| `bclk`          | `number`             | yes      | Bit clock (SCK) pin                                 |
| `ws`            | `number`             | yes      | Word select / LR clock pin                          |
| `dout`          | `number`             | no\*     | Data-out pin (to an amp/DAC); enables `write()`     |
| `din`           | `number`             | no\*     | Data-in pin (from a mic/codec); enables `capture()` |
| `dmaFrames`     | `number`             | no       | Frames per DMA buffer (audio-tuned default)         |
| `dmaBuffers`    | `number`             | no       | Number of DMA buffers (audio-tuned default)         |

\* At least one of `dout` or `din` must be provided.

### PDM mode (`mode: 'pdm'`)

PDM is receive-only, for digital PDM MEMS microphones (such as SPM1423 or MP34DT01).

| Option          | Type                 | Required | Description                  |
| --------------- | -------------------- | -------- | ---------------------------- |
| `sampleRate`    | `number`             | yes      | Sample rate in Hz            |
| `bitsPerSample` | `16 \| 32`           | no       | Bits per sample (default 16) |
| `channels`      | `'mono' \| 'stereo'` | no       | Slot mode (default `'mono'`) |
| `clk`           | `number`             | yes      | PDM clock pin                |
| `din`           | `number`             | yes      | PDM data-in pin              |
| `dmaFrames`     | `number`             | no       | Frames per DMA buffer        |
| `dmaBuffers`    | `number`             | no       | Number of DMA buffers        |

::: warning PDM support is chip-dependent
PDM RX is available on the classic ESP32 and ESP32-S3, but not on every C/H-series target. On a chip without PDM RX, `I2s()` returns a `ChannelInitFailed` error.
:::

### RP2350

The RP2350 (Raspberry Pi Pico 2 and Pico 2 W) has no I2S controller, so a PIO state machine drives the bus. That sets a few limits:

- `ws` must be the GPIO right after `bclk` (for example `bclk: 10, ws: 11`).
- A port sends or receives, not both: pass `dout` or `din`.
- Standard mode only; `mode: 'pdm'` returns `ChannelInitFailed`.
- A mono writer sends each sample in both slots, and a receiver always reads 32-bit slots.

## Samples

`write()` accepts typed sample arrays keyed to `bitsPerSample`:

- `bitsPerSample: 16` → `Int16Array`
- `bitsPerSample: 32` → `Int32Array`

Stereo data is interleaved `L,R,L,R…`; deinterleave it yourself. `capture()` always returns a packed `Int16Array` (it reads a 32-bit mono channel and converts in C).

::: tip Quiet 24-bit mics
Common I2S mics (INMP441, ICS-43434) are 24-bit samples left-justified in 32-bit slots and read quiet. Configure `bitsPerSample: 32, channels: 'mono'` and `capture()` packs them to usable 16-bit `Int16Array` values from the high bits; pass `gainBits` to boost the quiet signal.
:::

## Methods

### i2s.end()

```ts
end(): void
```

Stop the DMA, release the channels and the GPIO pins, and resolve any queued `write()` calls with `ok()`; samples not yet handed to DMA are dropped. Calling `end()` again does nothing. After `end()`, `write()` resolves `ok()`, `capture()` returns an empty `Int16Array`, and the first such call prints a warning. The handle keeps the hardware and its GPIO pins until you call `end()`, even when your code no longer refers to the handle.

### i2s.write(data)

```ts
write(data: I2sSamples | Uint8Array): Promise<Result<void, I2sError>>
```

Queue samples for transmission. Resolves once the chunk is handed to DMA. Only available when `dout` was provided.

A small bounded queue double-buffers writes so back-to-back `await`ed chunks play gapless. If you produce faster than realtime the queue fills and `write()` resolves `err(QueueFull)`; pace your writes (await the previous one, or drive from a timer). Element width must match `bitsPerSample` (`Int16Array` for 16-bit, `Int32Array` for 32-bit); a mismatch resolves `err(InvalidParam)`. A `Uint8Array` is sent as raw bytes.

For mono output, samples drive the left slot (relevant for mono amps like the MAX98357A).

### i2s.capture(frames, options?)

```ts
capture(frames: number, options?: {gainBits?: number}): Result<Int16Array, I2sError>
```

Blocking bulk read: returns exactly `frames` mono samples, already converted to 16-bit PCM in C, as one packed `Int16Array`. Requires a 32-bit mono channel (`bitsPerSample: 32, channels: 'mono'`) and a `din` pin. A `frames` value that is not a whole number from 1 to 16777216 returns `InvalidParam`.

It does the DMA read, the 24-in-32 → 16-bit conversion, the optional gain, and the packing in a single native call, with no per-chunk allocation or async machinery, so it can sustain high sample rates (for example streaming 48 kHz over HTTP).

The cost is that it **blocks the event loop** for roughly `frames / sampleRate` seconds while it drains the DMA, so timers and other async work stall during that window. Size `frames` to trade throughput against responsiveness: smaller frames block for less time and let the loop run more often between captures. Use it in a dedicated capture or streaming loop, not where the rest of the app must stay responsive.

`options.gainBits` left-shifts each sample (clamped to int16) to boost the typically-quiet mic signal; default `0` (faithful 16-bit levels).

For mono input, samples come from the left slot. INMP441-class mics select their slot via the SEL pin; if you capture silence, the mic is likely on the other slot, so wire SEL accordingly.

```ts twoslash
import {I2s} from 'mikro/i2s'
const mic = I2s(0, {
  bclk: 4,
  ws: 5,
  din: 6,
  sampleRate: 48000,
  bitsPerSample: 32,
  channels: 'mono',
}).orPanic('I2S init failed')
// ---cut---
// One 100 ms frame of 16-bit PCM, ready to send or write to a file.
const frame = mic.capture(4800).orPanic('capture failed')
console.log('captured %d samples', frame.length)
```

## Types

### I2sSamples

```ts
type I2sSamples = Int16Array | Int32Array
```

### I2sTx

```ts
interface I2sTx {
  write(data: I2sSamples | Uint8Array): Promise<Result<void, I2sError>>
}
```

### I2sRx

```ts
interface I2sRx {
  capture(frames: number, options?: {gainBits?: number}): Result<Int16Array, I2sError>
}
```

## Errors

### I2sError

| Variant             | Fields             | Description                                                                        |
| ------------------- | ------------------ | ---------------------------------------------------------------------------------- |
| `GpioInUse`         | `owner`, `message` | A pin is held by another handle, a peripheral, the console, the flash or the PSRAM |
| `InvalidGpio`       | `message`          | The chip has no such GPIO, or the GPIO cannot drive a signal                       |
| `ChannelInitFailed` | `message`          | Channel allocation or mode init failed                                             |
| `InvalidParam`      | `message`          | An option or `frames` is out of range, or a sample width mismatch                  |
| `WriteFailed`       | `message`          | Transmit failed                                                                    |
| `ReadFailed`        | `message`          | Receive failed                                                                     |
| `QueueFull`         | --                 | TX queue is full (producing faster than realtime)                                  |
| `NoRxPin`           | --                 | `capture()` called but no `din` configured                                         |
| `NoTxPin`           | --                 | `write()` called but no `dout` configured                                          |
