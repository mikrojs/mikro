import {env} from 'mikro/env'
import {available} from 'mikro/module'
import {describe, test} from 'mikro/test'

// Only built into firmware for chips with BLE.
// The simulator only stubs it, which has no cost worth recording. Skipped
// elsewhere so the file records nothing for that chip rather than a
// pedestal-only figure.
const onDevice = env.get('MIKRO_ENV') !== 'simulator'

describe.runIf(onDevice && available('mikro/ble'))('mikro/ble', () => {
  test('import', async () => {
    await import('mikro/ble')
  })
})
