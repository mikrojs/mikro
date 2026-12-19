Firmware features are now `ip`, `ble`, `i2s`, `matter`, `neopixel` and `wifi`, the names `features` in `mikro.config.ts` and `mikro flash --features` take. The CLI assumes `ip` and `neopixel` for firmware flashed before this release, which doesn't report them.

`mikro/http/server` needs the `ip` feature rather than `wifi`, and its types resolve under the `mikro:ip` condition. The presets grant it. If your `tsconfig.json` sets its own `customConditions`, add `mikro:ip`.

`mikro test` skips a test file that imports a module the firmware lacks and reports it as skipped. Features listed under `features` in `mikro.config.ts` still stop the run.
