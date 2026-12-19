Mikro.js now runs on the Raspberry Pi Pico 2 and Pico 2 W (RP2350), as an experimental target. `mikro` ships an image for each board: `pico2` for the Pico 2 and other RP2350 boards without a radio, and `pico2w` for the Pico 2 W. To install it on a new board, hold the BOOTSEL button while you plug it in, then run:

```sh
mikro flash --board pico2w
```

After that, `mikro flash` with no `--board` flashes the same board the device runs, and `mikro dev`, `mikro deploy`, `mikro test` and the other device commands work as on an ESP32. When picotool is installed, `mikro flash` uses it to reboot a running board; without picotool it reboots the board over USB and copies the image to its `RP2350` drive. `mikro erase` on a Pico needs picotool.

Both boards have GPIO, I2C, SPI, PWM, UART, NeoPixel, I2S, the filesystem, kv and sleep. The Pico 2 W adds WiFi, UDP, SNTP, HTTP, BLE and over-the-air app updates. The Pico 2 has no network stack, so a deploy of an app that imports `mikro/udp`, `mikro/sntp`, `mikro/http/request` or `mikro/http/server` to it is refused. Board packages of your own are still ESP32 only.
