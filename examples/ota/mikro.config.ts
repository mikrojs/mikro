import {defineConfig} from 'mikro'

import {ConfigSchema} from './app/ota.config.ts'

export default defineConfig({
  wifi: {country: 'NO'},
  logFile: true,
  otaConfigSchema: ConfigSchema,
})
