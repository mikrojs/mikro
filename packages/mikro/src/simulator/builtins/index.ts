import {bleBuiltin} from './ble.ts'
import {consoleBuiltin} from './console.ts'
import {gpioBuiltin} from './gpio.ts'
import {httpBuiltin} from './http.ts'
import {i2cBuiltin} from './i2c.ts'
import {i2sBuiltin} from './i2s.ts'
import {kvBuiltin} from './kv.ts'
import {matterBuiltin} from './matter.ts'
import {neopixelBuiltin} from './neopixel.ts'
import {nvsKvBuiltin} from './nvs-kv.ts'
import {otaClientBuiltin} from './ota-client.ts'
import {pwmBuiltin} from './pwm.ts'
import {sleepBuiltin} from './sleep.ts'
import {sntpBuiltin} from './sntp.ts'
import {spiBuiltin} from './spi.ts'
import type {BuiltinDefinition, BuiltinName} from './types.ts'
import {uartBuiltin} from './uart.ts'
import {wifiBuiltin} from './wifi.ts'

export type {BuiltinDefinition, BuiltinName} from './types.ts'

/** Module name mapping: builtin name → replaced module name */
export const builtinModuleNames: Record<BuiltinName, string> = {
  ble: 'native:mikro/ble',
  gpio: 'mikro/gpio',
  matter: 'mikro/matter',
  pwm: 'mikro/pwm',
  neopixel: 'mikro/neopixel',
  wifi: 'native:mikro/wifi',
  i2c: 'mikro/i2c',
  i2s: 'mikro/i2s',
  spi: 'mikro/spi',
  uart: 'mikro/uart',
  kv: 'native:mikro/rtc',
  nvs_kv: 'native:mikro/nvs_kv',
  ota_client: 'native:mikro/ota_client',
  sleep: 'native:mikro/sleep',
  http: 'native:mikro/http',
  sntp: 'native:mikro/sntp',
  console: 'native:console',
}

/** Default builtin implementations for the dev runner */
export const defaultBuiltins: Record<BuiltinName, BuiltinDefinition> = {
  ble: bleBuiltin,
  gpio: gpioBuiltin,
  matter: matterBuiltin,
  pwm: pwmBuiltin,
  neopixel: neopixelBuiltin,
  kv: kvBuiltin,
  nvs_kv: nvsKvBuiltin,
  ota_client: otaClientBuiltin,
  sleep: sleepBuiltin,
  wifi: wifiBuiltin,
  i2c: i2cBuiltin,
  i2s: i2sBuiltin,
  spi: spiBuiltin,
  uart: uartBuiltin,
  http: httpBuiltin,
  sntp: sntpBuiltin,
  console: consoleBuiltin,
}
