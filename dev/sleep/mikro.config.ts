import {defineConfig} from 'mikro'

export default defineConfig({
  // The test talks through console.log, which a deploy build strips by default.
  build: {logLevel: 'debug'},
})
