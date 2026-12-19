import {execFileSync} from 'node:child_process'
import {join} from 'node:path'

import {scriptsPath} from '@mikrojs/native/cmake'
import {expect, test} from 'vitest'

/* Pins the exact lists the CMake builds derive from runtime/modules.json, so
 * an accidental table edit (rename, reorder, dropped module) shows up here as
 * a reviewable diff instead of silently changing firmware contents. */

const script = join(scriptsPath, 'modules-list.js')

/** One of the lists the script prints, for the given gate flags. */
function run(list: string, ...args: string[]): string[] {
  const lists = JSON.parse(
    execFileSync(process.execPath, [script, ...args], {encoding: 'utf8'}),
  ) as Record<string, string>
  return (lists[list] ?? '').split(';')
}

const deviceBytecode = [
  'abort',
  'result',
  'schema',
  'fs',
  'http/server',
  'kv/nvs',
  'kv/rtc',
  'kv/shared',
  'module',
  'observable',
  'observable/lazy',
  'reader',
  'sleep',
  'sntp',
  'stdio',
  'stream',
  'sys',
  'udp',
]

const deviceNative = [
  'http_server',
  'nvs_kv',
  'rtc',
  'ota',
  'ota_client',
  'sleep',
  'sntp',
  'gpio',
  'i2c',
  'i2s',
  'spi',
  'uart',
  'pwm',
  'neopixel',
  'http',
]

// What an ESP32 build passes: lwIP, I2S and RMT are always in.
const esp32 = 'ip,i2s,neopixel'

test('bytecode list for a device build with BLE and WiFi', () => {
  expect(run('bytecode', `--features=${esp32},ble,wifi`)).toEqual([...deviceBytecode, 'ble'])
})

test('bytecode list for a device build without BLE', () => {
  expect(run('bytecode', `--features=${esp32},wifi`)).toEqual(deviceBytecode)
})

test('bytecode list is unchanged without WiFi (ip modules stay compiled)', () => {
  expect(run('bytecode', `--features=${esp32},ble`)).toEqual([...deviceBytecode, 'ble'])
})

test('bytecode list without ip drops the network modules', () => {
  expect(run('bytecode', '--features=ble')).toEqual([
    ...deviceBytecode.filter((m) => !['http/server', 'sntp', 'udp'].includes(m)),
    'ble',
  ])
})

test('bytecode list for the host build includes everything', () => {
  expect(run('bytecode', '--host')).toEqual([...deviceBytecode, 'ble'])
})

test('needs list names the native module each bytecode module imports', () => {
  const needs = [
    'http/server=native:mikro/http_server',
    'kv/nvs=native:mikro/nvs_kv',
    'kv/rtc=native:mikro/rtc',
    'sleep=native:mikro/sleep',
    'sntp=native:mikro/sntp',
  ]
  expect(run('needs', `--features=${esp32},wifi`)).toEqual(needs)
  expect(run('needs', '--host')).toEqual([...needs, 'ble=native:mikro/ble'])
})

test('native force-include list for a device build with BLE and WiFi', () => {
  expect(run('native', `--features=${esp32},ble,wifi`)).toEqual([
    ...deviceNative.slice(0, 7),
    'ble',
    ...deviceNative.slice(7),
    'wifi',
  ])
})

test('matter adds its native module (no bytecode) with its feature', () => {
  expect(run('bytecode', `--features=${esp32},wifi,matter`)).toEqual(deviceBytecode)
  expect(run('native', `--features=${esp32},matter`)).toEqual([
    ...deviceNative.slice(0, 7),
    'matter',
    ...deviceNative.slice(7),
  ])
})

test('native force-include list drops each module with its feature', () => {
  expect(run('native', `--features=${esp32}`)).toEqual(deviceNative)
  expect(run('native', '--features=')).toEqual([
    'nvs_kv',
    'rtc',
    'ota',
    'ota_client',
    'sleep',
    'gpio',
    'i2c',
    'spi',
    'uart',
    'pwm',
  ])
})

test('device builds must pass their features', () => {
  expect(() => run('bytecode')).toThrow()
})

test('unknown features are refused', () => {
  expect(() => run('bytecode', '--features=ip,lte')).toThrow()
})

test('wifi needs ip', () => {
  expect(() => run('bytecode', '--features=wifi')).toThrow()
})

test('feature list is the features asked for, in table order', () => {
  expect(run('features', `--features=wifi,ble,matter,${esp32}`)).toEqual([
    'ip',
    'ble',
    'matter',
    'i2s',
    'neopixel',
    'wifi',
  ])
  expect(run('features', `--features=${esp32},wifi`)).toEqual(['ip', 'i2s', 'neopixel', 'wifi'])
  expect(run('features', '--features=ble')).toEqual(['ble'])
  expect(run('features', '--features=')).toEqual([''])
  expect(run('features', '--host')).toEqual(['ip', 'ble', 'matter', 'i2s', 'neopixel', 'wifi'])
})
