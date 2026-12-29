# Matter light

A dimmable light exposed as a Matter accessory, driven by PWM, that
blinks when a controller asks it to identify itself. It is commissioned
over BLE: the controller (Apple Home, Google Home, Home Assistant,
chip-tool) sends WiFi credentials during pairing, so the device needs no
pre-set `WIFI_SSID`. The device
shows up as an uncertified accessory (test attestation credentials);
controllers warn about this and let you add it anyway.

## Firmware

`mikro/matter` is in the Matter image of the ESP32-C5, ESP32-C6 and
ESP32-S3. Flash it with:

```sh
pn mikro flash --features matter
```

Matter takes over the BLE stack and frees it once the device is paired,
so this image has no `mikro/ble`.

To pair from scratch, run `pn mikro erase` before flashing and remove the
accessory from the controller. Erasing clears the stored WiFi settings,
the homes the device belongs to and its pairing code. Without it, the
device rejoins its old network by itself and the controller skips the
WiFi step.

## Commissioning

An uncommissioned device advertises on power-up.

Each device generates its own pairing code the first time it starts and
keeps it in NVS. `matter.start()` returns the code and this example logs
it, so read it from the serial output:

```
Pair with code <11-digit code>
```

Type those 11 digits into Apple Home, Google Home or Home Assistant, or
pair with chip-tool, which sends the WiFi credentials over BLE:

```sh
chip-tool pairing code-wifi 0x11 <ssid> <passphrase> <11-digit code>
chip-tool onoff toggle 0x11 1
```

For a controller without Bluetooth, such as Home Assistant on a server,
set the WiFi credentials ahead of time in `.env`:

```
WIFI_SSID=<ssid>
WIFI_PASSPHRASE=<passphrase>
```

`--env-file` copies it to the device, and deletes the device's other variables:

```sh
pn mikro dev --env-file .env
```

The app then joins WiFi before `matter.start()`, which switches BLE off,
and controllers find the device on the network. Set `wifi.country` in
`mikro.config.ts` to the country you are in.

The accessory is offered under the device's own name, falling back to its
device id when it has never been named. The name is stored the first time
the device starts Matter, so name it before then with `pn mikro name set
"Desk lamp"`. Renaming the accessory in a controller app sticks there and
does not change the device's name.

`matter.decommission()` removes the device from every home, forgets the
WiFi credentials the controller delivered, and generates a new code. It
is the reliable way back to a pairable device: removing the accessory in
a controller app only drops that controller's fabric, and one that still
holds another keeps running with no way for any controller to find it.

## Run

```sh
pn mikro dev       # develop on connected device
pn mikro deploy    # build and deploy to device
```
