// The generic boards: the firmware without anything board-specific. For ESP32
// chips one board per chip, each with a no-ble and a no-ble+no-wifi image
// besides the full one, the ESP32 also with a no-wifi image, and the C5, C6
// and S3 with a Matter image. For the RP2350, two boards with a full image
// each, built from ports/rp2 with the Pico SDK: pico2 for the Pico 2 and
// boards like it, and pico2w, whose image drives the Pico 2 W's radio.
// The release builds them with `mikro fw build` (one image per CI job) into
// dist-fw/, and the CLI flashes them when a project has no board of its own.
// They ship with mikro, so apps never list them. Devices and registries know
// them by the short name.
// .github/workflows/firmware.yml lists the chips and images for its run form:
// update it when they change.
import {defineBoards} from 'mikro'

const LEAN_IMAGES = [{ble: false}, {ble: false, wifi: false}] as const
// mikro/matter, commissioned over BLE
const MATTER_IMAGES = [...LEAN_IMAGES, {matter: true}] as const

export default defineBoards({
  boards: {
    './esp32-generic': {
      chip: 'esp32',
      name: 'esp32-generic',
      description: 'Generic ESP32 board',
      // WiFi takes 17 KB of RAM on the ESP32 even when unused, which a BLE app
      // on a board without PSRAM needs
      images: [...LEAN_IMAGES, {wifi: false}],
    },
    './esp32c3-generic': {
      chip: 'esp32c3',
      name: 'esp32c3-generic',
      description: 'Generic ESP32-C3 board',
      images: LEAN_IMAGES,
    },
    './esp32c5-generic': {
      chip: 'esp32c5',
      name: 'esp32c5-generic',
      description: 'Generic ESP32-C5 board',
      images: MATTER_IMAGES,
    },
    './esp32c6-generic': {
      chip: 'esp32c6',
      name: 'esp32c6-generic',
      description: 'Generic ESP32-C6 board',
      images: MATTER_IMAGES,
    },
    './esp32s3-generic': {
      chip: 'esp32s3',
      name: 'esp32s3-generic',
      description: 'Generic ESP32-S3 board',
      sdkconfig: 'sdkconfig/esp32s3-generic.defaults',
      images: MATTER_IMAGES,
    },
    './pico2': {
      chip: 'rp2350',
      picoBoard: 'pico2',
      name: 'pico2',
      description: 'Raspberry Pi Pico 2',
    },
    './pico2w': {
      chip: 'rp2350',
      picoBoard: 'pico2_w',
      name: 'pico2w',
      description: 'Raspberry Pi Pico 2 W',
    },
  },
})
