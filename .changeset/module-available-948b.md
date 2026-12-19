`sys.board.features` and the `BoardFeature` type are gone. An app that reads `board.features` no longer type-checks, and on the device the property is `undefined`. To check whether the firmware has an optional module, use `available()` from `mikro/module`:

```ts
import {available} from 'mikro/module'

if (available('mikro/ble')) {
  const {ble} = await import('mikro/ble')
}
```
