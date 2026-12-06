import {defineConfig} from 'mikro'

// Joining WiFi from the app needs the country you are in. Pairing over BLE
// does not: the controller sends it.
export default defineConfig({wifi: {country: 'NO'}})
