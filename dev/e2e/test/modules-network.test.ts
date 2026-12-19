import {available} from 'mikro/module'
import {assert, describe, test} from 'mikro/test'

describe.runIf(available('mikro/wifi'))('module: wifi', () => {
  test('exports exist', async () => {
    const mod = await import('mikro/wifi')
    assert.type(mod.wifi, 'object')
    assert.type(mod.wifi.connect, 'function')
    assert.type(mod.wifi.disconnect, 'function')
    assert.type(mod.wifi.scan, 'function')
    assert.type(mod.wifi.status, 'function')
  })
})

describe.runIf(available('mikro/http/request'))('module: http/request', () => {
  test('exports exist', async () => {
    const mod = await import('mikro/http/request')
    assert.type(mod.request, 'function')
  })
})

describe.runIf(available('mikro/sntp'))('module: sntp', () => {
  test('exports exist', async () => {
    const mod = await import('mikro/sntp')
    assert.type(mod.sntp, 'object')
    assert.type(mod.sntp.sync, 'function')
  })
})
