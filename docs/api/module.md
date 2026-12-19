---
title: module
description: Check which modules the firmware carries, and unload modules you are done with
---

# module

```ts twoslash
import {available, withUnload} from 'mikro/module'
```

## available(specifier)

```ts
available(specifier: string): boolean
```

Returns `true` if the running firmware can load the module, without loading it. Use it to run code only on firmware that has an optional module, such as `mikro/ble` or `mikro/wifi`:

```ts twoslash
import {available} from 'mikro/module'
// ---cut---
if (available('mikro/ble')) {
  const {ble} = await import('mikro/ble')
  // advertise, serve GATT, …
}
```

Import the module with `import()`, not a static `import`. A static import of a module the firmware lacks fails when the app loads, before any of your code runs, and `mikro deploy` refuses it.

`available()` knows the modules that are part of the firmware:

- `mikro/*` builtins. Firmware built without BLE, WiFi or Matter lacks `mikro/ble`, `mikro/wifi` or `mikro/matter`.
- Native modules compiled into the firmware, from a package (`@acme/sensor`) or from the app (`#sensor`).

It returns `false` for everything else:

- Pure JavaScript packages, which deploy with your app.
- `native:*` names, which app code cannot import.
- Paths (`./util.ts`, `/lib/util.js`).

In the simulator, a device module the simulator stands in for, such as `mikro/gpio` or `mikro/ble`, counts as available.

## withUnload(mod, use)

```ts
withUnload<T extends object, R>(mod: Promise<T>, use: (mod: T) => R | Promise<R>): Promise<R>
```

Loads a dynamically imported module, runs `use` with it, then unloads it and reclaims its memory. See [Unload modules you're done with](/developing-for-microcontrollers#unload-modules-you-re-done-with).
