# sleep

Dev fixture that walks through [`mikro/sleep`](https://mikrojs.dev/api/sleep) on a device: light sleep and deep sleep, woken by the timer and by a GPIO pulled to GND. The log says what each step does, when to connect or disconnect the wake GPIO, and what result to expect.

The wake GPIO is 15 on the RP2350 and 0 on ESP32 chips, where a deep-sleep wake pin must be RTC-capable. The ESP32-C3 cannot wake from deep sleep on a GPIO, so its run skips that step.

## Run

```sh
pnpm install
pnpm dev
```

Cycle 1 ends each sleep on its timer; keep the wake GPIO disconnected. Cycle 2 ends each sleep on the GPIO; connect it to GND when the log says so. After each deep sleep the next boot prints what woke the board and how long it slept, from the RTC, which keeps counting through deep sleep.
