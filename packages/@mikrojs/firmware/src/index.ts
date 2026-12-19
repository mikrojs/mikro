/** ESP32 chips the firmware supports (e.g. "esp32c6"): it has settings for
 *  each. ALL_CHIPS adds the RP2 chips. */
export const CHIPS = ['esp32', 'esp32c3', 'esp32c5', 'esp32c6', 'esp32s3'] as const
export type Chip = (typeof CHIPS)[number]

/** CHIPS as a plain list, to check a string against. */
export const chips: readonly string[] = [...CHIPS]

/** RP2 chips: built from ports/rp2 with the Pico SDK, flashed as a UF2. */
export const RP2_CHIPS = ['rp2350'] as const
export type Rp2Chip = (typeof RP2_CHIPS)[number]

/** Every chip an image can be for. */
export const ALL_CHIPS = [...CHIPS, ...RP2_CHIPS] as const
export type AnyChip = (typeof ALL_CHIPS)[number]

/** How a chip's images are built and flashed: ESP-IDF and esptool, or the
 *  Pico SDK and a UF2. */
export type ChipFamily = 'esp' | 'rp2'

export function chipFamily(chip: string): ChipFamily | undefined {
  if ((CHIPS as readonly string[]).includes(chip)) return 'esp'
  if ((RP2_CHIPS as readonly string[]).includes(chip)) return 'rp2'
  return undefined
}

/** The file an RP2 image flashes, next to its firmware.json. */
export const UF2_FILE = 'mikrojs.uf2'
