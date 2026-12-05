import {gpioBuiltin} from './builtins/gpio.ts'
import {httpBuiltin} from './builtins/http.ts'
import {i2cBuiltin} from './builtins/i2c.ts'
import {spiBuiltin} from './builtins/spi.ts'
import type {BuiltinName} from './builtins/types.ts'
import {wifiBuiltin} from './builtins/wifi.ts'

/** Builtin names that get auto-scaffolded when first used without a user stub */
export const SCAFFOLDABLE_BUILTINS = new Set<BuiltinName>(['wifi', 'http', 'gpio', 'i2c', 'spi'])

/** Get the scaffold template for a builtin. Returns the source string from the default stub. */
export function getScaffoldTemplate(name: BuiltinName): string | undefined {
  if (!SCAFFOLDABLE_BUILTINS.has(name)) return undefined
  const templates: Partial<Record<BuiltinName, string>> = {
    wifi: wifiBuiltin.source,
    http: httpBuiltin.source,
    gpio: gpioBuiltin.source,
    i2c: i2cBuiltin.source,
    spi: spiBuiltin.source,
  }
  return templates[name]
}
