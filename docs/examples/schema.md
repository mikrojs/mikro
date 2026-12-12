---
title: Schema
description: Runtime data validation with typed schemas
---

# Schema

Validates untyped data with typed schemas, including optional fields and tagged unions. Use `mikro/schema` wherever untyped data enters your app (HTTP responses, serial messages, or storage). See the [schema API reference](/api/schema) for caveats, when to use it, and the full type surface.

## Hardware

- Any ESP32 board
- USB cable

## Code

```ts twoslash
import * as s from 'mikro/schema'

// Define a schema for sensor readings
const SensorReading = s.object({
  temperature: s.number(),
  humidity: s.number(),
  label: s.optional(s.string()),
})

// Define a schema for device commands using tagged unions
const Command = s.taggedUnion('type', {
  setInterval: s.object({ms: s.number()}),
  calibrate: s.object({offset: s.number()}),
  reset: s.object({}),
})

// ── Validate a sensor reading ───────────────────────────────────────

const goodReading: unknown = {temperature: 22.5, humidity: 45.2, label: 'living-room'}
const badReading: unknown = {temperature: 'warm', humidity: 45.2}

const result1 = s.parse(SensorReading, goodReading)
if (result1.ok) {
  console.log(`Temperature: ${result1.value.temperature}`)
  console.log(`Humidity: ${result1.value.humidity}`)
  console.log(`Label: ${result1.value.label ?? '(none)'}`)
} else {
  console.error('Invalid reading:', result1.error)
}

const result2 = s.parse(SensorReading, badReading)
if (result2.ok) {
  console.log('This should not happen')
} else {
  console.error('Caught bad reading:', result2.error)
}

// ── Validate a tagged union ─────────────────────────────────────────

const commands: unknown[] = [
  {type: 'setInterval', ms: 5000},
  {type: 'calibrate', offset: -1.2},
  {type: 'reset'},
  {type: 'explode'},
]

for (const cmd of commands) {
  const result = s.parse(Command, cmd)
  if (result.ok) {
    console.log(`Valid command: ${result.value.type}`)
  } else {
    console.error('Invalid command:', result.error)
  }
}
```

## Walkthrough

1. **Object schema.** `s.object({...})` describes the expected fields, and `s.optional()` marks fields that can be absent.

2. **Tagged union.** `s.taggedUnion('type', {...})` picks the branch by looking up `type` and injects the discriminator into each inferred branch type.

3. **Result-based validation.** `s.parse()` checks untyped values without throwing. On success, `result.value` is typed; on failure, `result.error` reports the failing path and reason.

## Create project

::: code-group

```sh [pnpm]
pnpm create mikro --template schema
```

```sh [npm]
npm create mikro -- --template schema
```

```sh [yarn]
yarn create mikro --template schema
```

```sh [bun]
bun create mikro --template schema
```

:::

## Run it

::: code-group

```sh [pnpm]
pnpm install
pnpm mikro flash  # only needed once per board
pnpm mikro dev
```

```sh [npm]
npm install
npx mikro flash  # only needed once per board
npx mikro dev
```

```sh [yarn]
yarn install
yarn mikro flash  # only needed once per board
yarn mikro dev
```

```sh [bun]
bun install
bunx mikro flash  # only needed once per board
bunx mikro dev
```

:::

The console prints the valid readings and commands, and clear error messages for the invalid ones.

[View source on GitHub](https://github.com/mikrojs/mikro/tree/main/examples/schema)
