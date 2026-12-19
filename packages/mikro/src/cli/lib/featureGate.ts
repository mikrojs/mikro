import {chipFamily} from '@mikrojs/firmware'

import {bundledBoards} from './boards.ts'
import type {BuildFeatures, NativeNeeds} from './build.ts'
import {customFirmwareOf} from './bundledFirmware.ts'
import type {ReadyEvent} from './session.ts'

/** One-line summary of a build's firmware needs (e.g.
 * `features: wifi (imported), ble (from config), @mikrojs/drivers/sh8601 (imported)`),
 * or undefined when there is nothing to report. */
export function formatFeaturesLine(features: BuildFeatures): string | undefined {
  const parts = [
    ...features.imported.map((f) => `${f} (imported)`),
    ...features.floor.map((f) => `${f} (from config)`),
    ...features.natives.imported.map((id) => `${id} (imported)`),
  ]
  return parts.length > 0 ? `features: ${parts.join(', ')}` : undefined
}

/** Compact features summary for agent/JSON result payloads, or undefined
 * (field omitted from the JSON) when the build needs nothing. */
export function agentFeatures(
  features: BuildFeatures | undefined,
): (Pick<BuildFeatures, 'imported' | 'floor' | 'optional'> & {natives?: NativeNeeds}) | undefined {
  if (features === undefined) return undefined
  const {imported, floor, optional, natives} = features
  const hasNatives = natives.imported.length > 0 || natives.optional.length > 0
  if (imported.length === 0 && floor.length === 0 && optional.length === 0 && !hasNatives) {
    return undefined
  }
  return hasNatives ? {imported, floor, optional, natives} : {imported, floor, optional}
}

/** The features of the device's firmware, or undefined for firmware that
 *  predates feature reporting, which is never gated. Firmware below protocol
 *  revision 4 has ip and neopixel without listing them: all of it is ESP32
 *  firmware with lwIP and RMT compiled in. */
export function deviceFeatures(
  ready: Pick<ReadyEvent, 'features' | 'protocolRev'>,
): Set<string> | undefined {
  if (ready.features === undefined) return undefined
  const features = new Set(ready.features)
  if ((ready.protocolRev ?? 0) < 4) {
    features.add('ip')
    features.add('neopixel')
  }
  return features
}

/** The RP2 boards whose image has every feature in `needed`: RP2 images are
 *  per board, so a different board's image is the fix, not `--features`. A
 *  board whose image isn't built has no features to check and is listed. */
function rp2Fix(needed: string[], list: (items: string[]) => string): string[] {
  const boards = bundledBoards().filter(
    (b) =>
      chipFamily(b.chip) === 'rp2' &&
      (b.features === undefined || needed.every((f) => b.features!.includes(f))),
  )
  if (boards.length === 0) return [`No RP2 board image that ships with mikro has ${list(needed)}.`]
  return [
    `To deploy this app, flash the image of a board with ${list(needed)}:`,
    '',
    ...boards.map((b) => `  mikro flash --board ${b.name}`),
  ]
}

/** Error message when the connected device's firmware lacks something the app
 * needs: a feature that a statically imported builtin requires or that the
 * config's `features` floor declares, or a package native module the firmware
 * was not built with. Undefined when the deploy may proceed. Legacy firmware
 * reports neither list and is never gated; dynamic-only import()s never gate
 * unless the floor names their feature. */
export function missingFeaturesError(
  features: BuildFeatures | undefined,
  ready: Pick<ReadyEvent, 'board' | 'chip' | 'features' | 'fw' | 'natives' | 'protocolRev'>,
): string | undefined {
  if (features === undefined) return undefined
  // `fw`, not `board`: a generic image flashed for a board reports the board
  const firmware = ready.fw ?? ready.board ?? ready.chip ?? 'unknown'
  const sections: string[] = []
  const device = deviceFeatures(ready)
  const missing = device === undefined ? [] : features.imported.filter((f) => !device.has(f))
  const missingFloor = device === undefined ? [] : features.floor.filter((f) => !device.has(f))
  if (missing.length > 0 || missingFloor.length > 0) {
    // Surplus device features (device ⊃ required ∪ floor) draw no warning:
    // full firmware is the default (slimming is opt-out), so surplus is the
    // normal case. Surfacing it is a future `mikro doctor` concern.
    const reasons = [
      ...missing.map((feature) => {
        const mods = (features.modules[feature] ?? []).map((m) => `mikro/${m}`).join(', ')
        return `  - ${feature}: imported as ${mods}`
      }),
      ...missingFloor.map((feature) => `  - ${feature}: listed under features in mikro.config.ts`),
    ]
    const all = [...missing, ...missingFloor]
    const list = (items: string[]) =>
      items.length === 1
        ? items[0]!
        : `${items.slice(0, -1).join(', ')} and ${items[items.length - 1]!}`
    const named = list(all)
    // Everything the app needs, not just what is missing: the leanest image
    // with only the missing features may lack others the device has now.
    const needed = [...new Set([...features.imported, ...features.floor])]
    // Custom firmware gets its own advice: `mikro flash` would replace that
    // build with a stock image.
    const custom = customFirmwareOf(ready)
    // `--features`: plain `mikro flash` keeps the image the device runs, which
    // may be one of a board's leaner images; this picks the leanest with what
    // the app needs.
    const flash = `  mikro flash --features ${needed.join(',')}`
    const rp2 = ready.chip !== null && ready.chip !== undefined && chipFamily(ready.chip) === 'rp2'
    const fix = rp2
      ? [`The device currently runs the ${firmware} firmware.`, ...rp2Fix(needed, list)]
      : custom === undefined
        ? [
            `The device currently runs the ${firmware} firmware.`,
            `To deploy this app, flash the leanest of its images with ${list(needed)}:`,
            '',
            flash,
          ]
        : [
            `The device currently runs custom firmware "${custom}".`,
            `If that is one of a board package's leaner images, flash the leanest of the ` +
              `board's images with ${list(needed)}:`,
            '',
            flash,
            '',
            `Otherwise rebuild that firmware with ${named}, then flash it:`,
            '',
            '  mikro flash --build-dir <your-firmware-build>',
          ]
    sections.push(
      [
        all.length > 1
          ? "This app needs firmware features that the connected device's current firmware does not support:"
          : "This app needs a firmware feature that the connected device's current firmware does not support:",
        '',
        ...reasons,
        '',
        ...fix,
      ].join('\n'),
    )
  }
  if (ready.natives !== undefined) {
    const built = new Set(ready.natives)
    const absent = features.natives.imported.filter((id) => !built.has(id))
    if (absent.length > 0) {
      const one = absent.length === 1
      const it = one ? 'it' : 'them'
      sections.push(
        [
          `This app imports ${one ? 'a native module' : `${absent.length} native modules`} that ` +
            `the device's firmware (${firmware}) was not built with:`,
          // The owner is `<package>/<dir>`: worth showing only when it is not the specifier.
          ...absent.map((id) => {
            const owner = features.natives.owners[id]
            return owner === undefined || owner === id ? `  ${id}` : `  ${id} (${owner})`
          }),
          // Not plain `mikro flash`: that installs the generic firmware.
          `Flash firmware that includes ${it}: the image of a board package whose firmware ` +
            `lists ${it},`,
          '  mikro flash --board <board>',
          `or a build of your firmware project, with ${it} in its MIKROJS_NATIVE_MODULES:`,
          '  mikro flash --build-dir <your-firmware-build>',
          // Stock firmware: the user may have no firmware project yet.
          ...(customFirmwareOf(ready) === undefined
            ? ['To create a firmware project, see https://mikrojs.dev/develop/custom-firmware']
            : []),
        ].join('\n'),
      )
    }
  }
  return sections.length > 0 ? sections.join('\n\n') : undefined
}
