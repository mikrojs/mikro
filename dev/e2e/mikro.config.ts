import {defineConfig, type FirmwareFeature} from 'mikro'

// The CLI evaluates this file in Node.
const env = (globalThis as {process?: {env: Record<string, string | undefined>}}).process?.env

export default defineConfig({
  // `mikro test` skips a file that imports a module the firmware lacks, but
  // stops on firmware without a feature listed here, so a broken image cannot
  // pass by skipping. The default is the stock ESP32 firmware; firmware with
  // less names its own, e.g. E2E_FEATURES=ble.
  features: (env?.E2E_FEATURES?.split(',').filter(Boolean) as FirmwareFeature[] | undefined) ?? [
    'ip',
    'ble',
    'i2s',
    'neopixel',
    'wifi',
  ],
  wifi: {country: 'NO'},
  // Exercised by test/logfile.test.ts; also means every suite run soaks
  // the file-logger tap under real console traffic. flush: 'line' so the
  // test can probe with console.log instead of error-level output (which
  // renders red in the suite).
  logFile: {flush: 'line'},
})
