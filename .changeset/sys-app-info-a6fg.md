**Breaking:** an app can no longer import its own `package.json`: `mikro build` fails, and the recommended ESLint config reports `@mikrojs/no-package-json-import`. Read the name and version from `mikro/sys` instead:

```ts
// Before
import pkg from '../package.json' with {type: 'json'}
console.log(pkg.version)

// After
import {app} from 'mikro/sys'
console.log(app.version)
```

`app.name` and `app.version` are `undefined` when `package.json` does not have them. No other field of `package.json` is available on the device. A dependency's `package.json` can still be imported. Custom firmware needs a rebuild against this release before apps can use `app`.
