Mikro.js now runs on QuickJS-NG v0.19.0, which uses a new bytecode version. An app already on a device will not load on the new firmware. Flash the firmware, then deploy the app again:

```sh
mikro flash
mikro deploy
```

`performance.timeOrigin` is now the wall-clock time when the runtime started, instead of time since boot. If the clock is not set at startup, `performance.timeOrigin` is near 1970 and does not change after the clock syncs.
