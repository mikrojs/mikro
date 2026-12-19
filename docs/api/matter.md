---
title: matter
description: Expose the device as a Matter accessory
---

# matter

```ts twoslash
import {matter, OnOffLight} from 'mikro/matter'
```

`mikro/matter` turns the device into a Matter accessory over WiFi, for Apple Home, Google Home, Home Assistant and chip-tool. The device uses test attestation credentials, so controllers warn that it is uncertified.

The [TypeScript presets](/config#tsconfig-presets) of the ESP32-C5, ESP32-C6 and ESP32-S3 include `mikro/matter`.

## Firmware

The ESP32-C5, ESP32-C6 and ESP32-S3 have a Matter image. Flash it with:

```sh
mikro flash --features matter
```

The controller pairs with the device over Bluetooth and gives it the WiFi credentials, so the app needs no WiFi code. If your controller has no Bluetooth, such as Home Assistant on a server, connect to WiFi with [`mikro/wifi`](/api/wifi) before `matter.start()`, and the device pairs over the network instead.

Matter uses Bluetooth itself, so the image has no [`mikro/ble`](/api/ble). It also leaves less room for app files: about 1.1 MB instead of 1.4 MB on a 4 MB chip.

::: warning Switching erases the device
Switching a device to or from the Matter image erases its app files and settings: env, kv data, WiFi and its name. `mikro flash` asks for `--force`. Deploy the app again afterwards.
:::

To keep `mikro/ble`, build a variant that pairs over IP only from `esp32/` in the Mikro.js repository, as described in [Variant builds](/develop/building-firmware#variant-builds): `sdkconfig.matter-c6` for the ESP32-C6, or `sdkconfig.matter` for an ESP32-S3 with 8 MB flash. The app then connects to WiFi with [`mikro/wifi`](/api/wifi) before `matter.start()`.

## Usage

```ts twoslash
import {matter, OnOffLight} from 'mikro/matter'

const light = OnOffLight().orPanic('failed to add the light')

light.onChange.subscribe(({on}) => {
  console.log('light is', on)
})

const started = await matter.start()
if (!started.ok) {
  console.error('Matter start failed:', started.error)
} else if (!started.value.commissioned) {
  console.log('Pairing code: %s', started.value.manualCode)
}
```

Add every endpoint before `matter.start()`. A device takes at most 15. Controllers identify an endpoint by its number, which follows creation order, so keep that order once the device is paired.

The stack runs until the device restarts. `mikro test` runs each file in a fresh runtime of the same boot, so only the first file can start it.

## Pairing

An unpaired device gets its pairing code from `start()`. Log `manualCode`, or show `qrCode` as a QR code on a display. In Apple Home, Google Home or Home Assistant, add an accessory and enter the 11 digits. The controller warns that the accessory is not certified; add it anyway.

By default each device makes a random pairing code, and `decommission()` replaces that code. For a code that stays the same, for example on a printed label, run [`mikro matter provision`](/cli#mikro-matter) with the device connected. The CLI derives the code from the device ID and a secret in `matter.json` (`~/.config/mikro/` on Linux, `~/Library/Preferences/mikro/` on macOS, mode `0600`), and `mikro matter code --device <ID>` shows the code again without a connection for any device in `matter.json`. `decommission()` keeps a provisioned code; `nvsStorage.clear({full: true})`, `mikro erase` and switching to or from the Matter image erase it. `mikro matter rotate` gives the device a new code for the next pairing; homes the device already belongs to stay paired.

[chip-tool](https://project-chip.github.io/connectedhomeip-doc/development_controllers/chip-tool/chip_tool_guide.html) is the Matter SDK's command-line controller. It pairs and controls a device from a computer, with no phone or home hub, and prints each step of pairing. Use it when a controller app only reports that pairing failed.

For the Matter image, pair with `pairing code-wifi`, which sends the WiFi credentials over BLE. For a variant that pairs over IP, use `pairing code`. `0x11` is the node ID you give the device, and `onoff toggle 0x11 1` switches the light on endpoint 1:

```sh
chip-tool pairing code-wifi 0x11 <ssid> <passphrase> <11-digit code>
chip-tool pairing code 0x11 <11-digit code>
chip-tool onoff toggle 0x11 1
```

[`matter-light`](https://github.com/mikrojs/mikro/tree/main/examples/matter-light) is a complete app for the Matter image: a dimmable light that blinks to identify itself.

## The matter object

### matter.start()

```ts
matter.start(): Promise<Result<MatterInfo, MatterError>>
```

Starts the stack. The result holds `commissioned`, `ble` (whether a controller can pair over BLE), the 11-digit `manualCode` and the `qrCode` payload (`MT:...`). Each device generates a random pairing code on first start and keeps that code in flash, unless `mikro matter provision` already set a pairing code.

If the stored code can't be read, an unpaired device gets `StartFailed`: call `decommission()` to make a new code, or run `mikro matter provision` to write a provisioned code again. A paired device keeps working, with empty `manualCode` and `qrCode`.

`start()` brings up BLE, which holds a large block of internal RAM until BLE shuts down: shortly after `start()` returns for a paired device or one already on WiFi, otherwise once the device is paired. Large DMA buffers, such as an [I2S](/api/i2s) ring, take internal RAM too, so call `start()` before you create them. If BLE can't start, `start()` still succeeds with `ble: false`, and the device pairs over the network once it is on WiFi.

### matter.decommission()

```ts
matter.decommission(): Promise<Result<never, MatterError>>
```

Removes the device from every home, forgets the WiFi credentials a controller delivered, creates a new pairing code (or keeps the code from `mikro matter provision`) and restarts. The promise resolves only with an error; on success the app keeps running for the few seconds until the restart. App files, env and kv data are kept.

Removing the accessory in a controller app drops only that controller. Use `decommission()` to make the device pairable again, or [`mikro matter decommission`](/cli#mikro-matter) with the device connected while Matter is running.

### matter.commissioned

Whether the device belongs to at least one home.

### matter.onEvent

An [Observable](/api/observable) of `{type}` for the stack's lifecycle: `commissioning-complete`, `session-established`, `connectivity-established`, `connectivity-lost`, `ip-address-changed`, `dnssd-initialized`, `server-ready`, `fail-safe-expired`, `fabric-removed`, `ble-connected`, `ble-disconnected`, `ble-advertising-changed` and `ble-deinitialized`.

## Endpoints

Each factory returns `Result<Endpoint, MatterError>` and takes an optional initial state. Leave a key out to keep the value the device had before its last restart; it arrives through `onChange` once `start()` finishes.

### Lights and plugs

| Factory                         | State                                                               |
| ------------------------------- | ------------------------------------------------------------------- |
| `OnOffLight`, `OnOffPlug`       | `on`                                                                |
| `DimmableLight`, `DimmablePlug` | `on`, `level`                                                       |
| `ColorTemperatureLight`         | `on`, `level`, `colorTemperature`                                   |
| `ExtendedColorLight`            | `on`, `level`, `colorTemperature`, `hue`, `saturation`, `colorMode` |

A plug has the same keys as the light; controllers show it as an outlet. Both the device and controllers set these keys.

| Key                | Value                                                               |
| ------------------ | ------------------------------------------------------------------- |
| `on`               | `true` when on                                                      |
| `level`            | Brightness of a light or output of a plug, in percent from 1 to 100 |
| `colorTemperature` | White color temperature in kelvin, e.g. 2700 (warm) to 6500 (cool)  |
| `hue`              | Degrees, 0 to 360                                                   |
| `saturation`       | Percent, 0 to 100                                                   |
| `colorMode`        | What the controller last set: `'temperature'` or `'color'`          |

Turning the light off leaves `level` as it was, so drive the output from both `on` and `level`. Matter has 254 steps of level, so a level a controller sets is usually a fraction, such as 49.8. A color a controller sends as CIE xy arrives as `hue` and `saturation`.

### Sensors

The device sets these with `update()`; controllers only read them.

| Factory             | State         | Value                                                               |
| ------------------- | ------------- | ------------------------------------------------------------------- |
| `TemperatureSensor` | `temperature` | °C                                                                  |
| `HumiditySensor`    | `humidity`    | Relative humidity in percent                                        |
| `PressureSensor`    | `pressure`    | hPa                                                                 |
| `LightSensor`       | `illuminance` | Lux                                                                 |
| `FlowSensor`        | `flow`        | m³/h                                                                |
| `AirQualitySensor`  | `airQuality`  | `good`, `fair`, `moderate`, `poor`, `very-poor` or `extremely-poor` |
| `ContactSensor`     | `contact`     | `true` when closed, e.g. a door reed switch with the door shut      |
| `OccupancySensor`   | `occupied`    | `true` when someone is there                                        |

Every value but `contact` and `occupied` can be `undefined`, meaning unknown.

### Fan

| Key             | Value                                                                                             |
| --------------- | ------------------------------------------------------------------------------------------------- |
| `mode`          | `off`, `low`, `medium`, `high` or `auto`                                                          |
| `targetPercent` | Speed a controller asked for, in percent; `undefined` in `auto`, where the device picks the speed |
| `percent`       | Current speed in percent, 0 to 100                                                                |

Drive the fan toward `targetPercent` and report its speed with `update({percent})`.

### WindowCovering

A motorized blind, shade or curtain.

| Key        | Value                                                         |
| ---------- | ------------------------------------------------------------- |
| `target`   | Position a controller asked for, in percent open              |
| `position` | Current position in percent open: 0 is closed, 100 fully open |

Either can be `undefined`, meaning not set or unknown. Drive the motor toward `target` and report progress with `update({position})`.

### WaterValve

| Key          | Value                                                                                     |
| ------------ | ----------------------------------------------------------------------------------------- |
| `targetOpen` | Whether a controller wants the valve open. Only controllers set it; `update()` rejects it |
| `open`       | Whether the valve is open now                                                             |

Drive the valve and report the result with `update({open})`. A timed open closes by itself: `targetOpen` turns `false`.

### Thermostat

| Key               | Value                                                                                 |
| ----------------- | ------------------------------------------------------------------------------------- |
| `mode`            | `off`, `heat`, `cool` or `auto`                                                       |
| `heatingSetpoint` | °C, within the heating limits                                                         |
| `coolingSetpoint` | °C, within the cooling limits                                                         |
| `temperature`     | Measured room temperature in °C, or `undefined` when unknown. Only the device sets it |

`Thermostat(initial, {limits})` sets the setpoint ranges. Controllers cannot set a value outside them, and `update()` rejects one. The defaults are heating 0 to 30 °C and cooling 2 to 32 °C. Cooling must stay at least 2 °C above heating at both ends, and a range you leave out sits 2 °C from the other:

```ts
// Heating 5 to 25 °C, cooling 7 to 27 °C
const thermostat = Thermostat({}, {limits: {heating: [5, 25]}}).orPanic('thermostat')
```

### GenericSwitch

A button with no state, for automations in a controller. The app detects the gesture and reports it with `press()`, `doublePress()` or `longPress()`.

### Endpoint members

- `id`: the endpoint number.
- `state`: the current values. Not on `GenericSwitch`.
- `update(changes)`: changes values from the device side. Not on `GenericSwitch`. Before `start()` has finished, the values are kept and sent after it; the console reports one the stack then rejects.
- `onChange`: changes made by a controller or by the stack, on lights, plugs, `Fan`, `WindowCovering`, `WaterValve` and `Thermostat`.
- `onIdentify`: `{on, effect?}`, a request to show which accessory this is. An `effect` (`blink`, `breathe`, `okay`, `channel-change`) happens once and no stop follows.

## Vendor and product name

Set the names controllers show under the accessory's details in [`mikro.config.ts`](/config#matter). They deploy with the app, so changing them needs no new firmware:

```ts twoslash
import {defineConfig} from 'mikro'

export default defineConfig({
  matter: {vendorName: 'Acme', productName: 'Desk lamp'},
})
```

Without them the vendor name is `Mikro.js` and the product name is the board name, cut to 32 bytes. A controller may keep showing the old names of a device that is already paired.

The vendor and product ids are firmware settings (`CONFIG_DEVICE_VENDOR_ID`, `CONFIG_DEVICE_PRODUCT_ID`), tied to the attestation certificate.

## Device name

Controllers offer the device's own name (`deviceName()` from [`mikro/sys`](/api/sys)), or its id when it has never been named. The name is stored the first time the device starts Matter and kept from then on, so name the device before that, with [`mikro name set`](/cli#mikro-name). Renaming the accessory in a controller app does not change the device's name.

## Errors

| `name`               | Meaning                                                                                                   |
| -------------------- | --------------------------------------------------------------------------------------------------------- |
| `AlreadyStarted`     | A factory or `start()` ran after the stack started                                                        |
| `NotStarted`         | A switch press or `decommission()` before `start()` finished                                              |
| `TooManyEndpoints`   | The device has its maximum number of endpoints                                                            |
| `CreateFailed`       | The endpoint could not be added                                                                           |
| `InvalidValue`       | An unknown key, or a value outside what the key accepts                                                   |
| `StartFailed`        | The stack did not start, or it runs but an unpaired device has no pairing code to show                    |
| `UpdateFailed`       | The stack rejected a value or a switch event                                                              |
| `DecommissionFailed` | The pairing code could not be erased, so nothing was reset; or the device did not restart after the reset |

## Simulator

In `mikro sim`, endpoints validate and hold state, `start()` returns the Matter SDK's published test code, and no controller connects.
