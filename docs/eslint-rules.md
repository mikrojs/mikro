---
title: ESLint Rules
description: Lint rules that enforce Mikro.js conventions
---

# ESLint Rules

Mikro.js ships `@mikrojs/eslint-plugin`, a set of ESLint rules that enforce the [error handling](/error-handling) conventions and catch patterns that don't work well on microcontrollers. The plugin is enabled by default in new projects.

## Setup

Add the recommended config to your `eslint.config.ts`:

```ts
import mikrojs from '@mikrojs/eslint-plugin'

export default [...mikrojs.configs.recommended]
```

This enables all rules below with their default severities.

## Rules

### `@mikrojs/no-unhandled-result` {#no-unhandled-result}

**Severity:** error

Flags `Result` return values that aren't handled. If a function returns `Result<T, E>` or `Promise<Result<T, E>>` and the call expression isn't assigned to a variable or used in an expression, the error is silently lost.

```typescript
// Bad: error is silently ignored
sensor.read()

// Good: error is checked
const result = sensor.read()
if (!result.ok) return result
```

### `@mikrojs/no-throw` {#no-throw}

**Severity:** error

Flags `throw` statements. Return expected errors as `Result` values instead. For unrecoverable situations, use `panic()` from `mikro/sys`.

```typescript
// Bad
throw new Error('sensor failed')

// Good
return err(SensorError.ReadFailed('sensor failed'))

// Good (for unrecoverable situations)
panic('sensor hardware is missing')
```

### `@mikrojs/no-try-catch` {#no-try-catch}

**Severity:** error

Flags `try/catch` blocks. Mikro.js functions return `Result` values, so `try/catch` is not necessary. `try/finally` for cleanup is allowed.

```typescript
// Bad
try {
  const value = sensor.read()
} catch (err) {
  console.error(err)
}

// Good
const result = sensor.read()
if (!result.ok) {
  console.error(result.error)
}

// Allowed (try/finally for cleanup)
try {
  doSomething()
} finally {
  cleanup()
}
```

Some standard JavaScript functions throw on bad input, such as `JSON.parse()` on invalid JSON. Call them through `safe()` instead of catching; see [`no-unsafe-builtins`](#no-unsafe-builtins).

For other code that throws, such as a library or a native module function, use [`tryCall()`](/api/result#trycall), which returns the outcome as a `Result`.

### `@mikrojs/no-unsafe-builtins` {#no-unsafe-builtins}

**Severity:** error

Flags direct calls to standard functions that throw on bad input. Call them through [`safe()`](/api/result#safe) from `mikro/result`, which returns the outcome as a `Result`. The editor offers a fix that rewrites the call.

| Function                          | Throws        | When                                           |
| --------------------------------- | ------------- | ---------------------------------------------- |
| `JSON.parse`                      | `SyntaxError` | invalid JSON                                   |
| `JSON.stringify`                  | `TypeError`   | a circular reference or a BigInt               |
| `atob`                            | `SyntaxError` | malformed base64                               |
| `btoa`                            | `RangeError`  | a character above U+00FF                       |
| `decodeURI`, `decodeURIComponent` | `URIError`    | a malformed `%`-sequence                       |
| `encodeURI`, `encodeURIComponent` | `URIError`    | a lone surrogate                               |
| `RegExp`                          | `SyntaxError` | an invalid pattern or flags                    |
| `String.fromCodePoint`            | `RangeError`  | a negative, fractional or too large code point |

`new RegExp()` with only literal arguments is not flagged, since its author can see whether the pattern is valid. Neither is `JSON.stringify()` of plain data: strings, numbers, booleans, null, and object or array literals of those.

```typescript
// Bad: invalid input throws
const config = JSON.parse(text)

// Good: invalid input is an Err
const config = safe(JSON.parse, text)
if (!config.ok) return err(new Error('invalid config', {cause: config.error}))
```

The rule also flags a `safe()` call whose first argument isn't one of these functions. That throws a `TypeError` at runtime.

### `@mikrojs/no-promise-reject` {#no-promise-reject}

**Severity:** error

Flags `Promise.reject()` calls and `reject()` callback invocations. Use `err()` from `mikro/result` instead.

```typescript
// Bad: caller has to try/catch to handle this
async function readSensor(): Promise<number> {
  const result = sensor.read()
  if (!result.ok) return Promise.reject(new Error('read failed'))
  return result.value
}

// Good: caller sees the error in the return type
async function readSensor(): Promise<Result<number, GpioError>> {
  const result = sensor.read()
  if (!result.ok) return result
  return ok(result.value)
}
```

### `@mikrojs/no-dot-catch` {#no-dot-catch}

**Severity:** error

Flags `.catch()` on promises. Return async errors as `Result` values instead of catching them with `.catch()`.

```typescript
// Bad
fetchData().catch((err) => console.error(err))

// Good
const result = await fetchData()
if (!result.ok) console.error(result.error)
```

A promise that rejects, such as one from a library, becomes a `Result` with [`tryCall()`](/api/result#trycall): `await tryCall(() => lib.download(url))`.

### `@mikrojs/no-eval` {#no-eval}

**Severity:** error

Flags `eval()` calls and `new Function()` expressions. Runtime compilation is expensive on constrained devices and poses security risks.

### `@mikrojs/no-intl` {#no-intl}

**Severity:** error

Flags access to the `Intl` API. The Intl API is not available in QuickJS-NG. Use manual formatting or a lightweight library instead.

### `@mikrojs/no-temporal` {#no-temporal}

**Severity:** error

Flags access to the `Temporal` API. The Temporal API is not available in QuickJS-NG. Use `Date` or a lightweight library instead.

### `@mikrojs/no-bigint` {#no-bigint}

**Severity:** error

Flags `BigInt` literals (such as `1n`), `BigInt(...)`, `BigInt.*`, `BigInt64Array`, and `BigUint64Array`. The `BigInt` intrinsic is omitted from the Mikro.js runtime to save flash and RAM.

### `@mikrojs/no-device-imports-in-config` {#no-device-imports-in-config}

**Severity:** error

Flags `mikro/*` imports and exports inside build-time config files (the rule defaults to `mikro.config.ts` and `mikro.config.js`, configurable with `{configFiles: string[]}`; the recommended ESLint config lints only `.ts` and `.tsx` files). Config files run in Node.js on the host, where device runtime modules do not exist. Import config helpers such as `defineConfig` from `'mikro'` instead.

### `@mikrojs/no-package-json-import` {#no-package-json-import}

**Severity:** error

Flags an import of the app's own `package.json`, the one in the folder ESLint runs in. The build refuses it too: the device gets a `package.json` the build writes, not yours. Read the name and version from [`app`](/api/sys#app) instead. Config files such as `mikro.config.ts` run in Node, so the rule skips them; disable it for other files that run on your computer.

```typescript
// Bad
import pkg from '../package.json' with {type: 'json'}

// Good
import {app} from 'mikro/sys'
console.log('%s %s', app.name, app.version)
```

### `@mikrojs/no-untraced-file-read` {#no-untraced-file-read}

**Severity:** warn

Flags a `readFile` or `readStream` from `mikro/fs` whose path starts as an app file but is made at runtime. The build only deploys the files it can tell the app reads (see [App files](/api/fs#app-files)), so such a file is missing on the device unless [`build.include`](/config#buildinclude) lists it.

```typescript
// Flagged: the build can't tell which file this is
readFile(`${import.meta.dirname}/static/${name}`)

// Good: the build deploys app/static/logo.pbm
readFile(`${import.meta.dirname}/static/logo.pbm`)
```

A path that starts with a variable is not flagged, since it may be an absolute path to data.

### `@mikrojs/no-sparse-arrays` {#no-sparse-arrays}

**Severity:** warn

Flags array literals with holes (for example `[1,,3]`) and `delete` on array elements. Use `Array.prototype.splice()` or `filter` instead.

## Opt-in rules

The recommended config leaves these off. Turn one on in your `eslint.config.ts`:

```ts
import mikrojs from '@mikrojs/eslint-plugin'

export default [...mikrojs.configs.recommended, {rules: {'@mikrojs/prefer-ts-extension': 'error'}}]
```

### `@mikrojs/prefer-ts-extension` {#prefer-ts-extension}

Flags a relative import that names a `.js` file when only the `.ts` (or `.tsx`) source exists, such as `import {x} from './util.js'` next to `util.ts`. `--fix` rewrites it to `./util.ts`. Imports of real `.js` files are left alone.
