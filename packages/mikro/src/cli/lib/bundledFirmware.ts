import {bundledBoards} from './boards.ts'

/** The bundled board whose name the device reports as its firmware (`fw`),
 *  for its chip: an RP2 chip has several (pico2, pico2w). */
function bundledNameOf(ready: {
  fw?: string | undefined
  chip?: string | null | undefined
}): string | undefined {
  return bundledBoards().find((b) => b.name === ready.fw && b.chip === ready.chip && b.dir)?.name
}

/** A board on the generic firmware, as the device reports it: the board's
 *  name `mikro flash` wrote in, and the generic board it runs. */
export interface DeviceBoard {
  name: string
  firmware: string
}

/**
 * The board a device runs the bundled generic firmware as, when `mikro flash`
 * wrote a board's name into it, else undefined. A reflash keeps that name, as
 * it keeps the device's image. `bundledName` is injectable for tests.
 */
export function genericBoardOf(
  ready: {
    fw?: string | undefined
    board?: string | undefined
    chip?: string | null | undefined
  },
  bundledName: string | undefined = bundledNameOf(ready),
): DeviceBoard | undefined {
  if (ready.fw === undefined || ready.board === undefined || ready.board === ready.fw) {
    return undefined
  }
  return ready.fw === bundledName ? {name: ready.board, firmware: ready.fw} : undefined
}

/**
 * The device's reported firmware identity when it is NOT the firmware
 * bundled with this CLI, else undefined. Drives the auto-reflash guard: the
 * CLI only flashes its bundled prebuilt over a device whose identity matches
 * the name in that image's firmware.json, so a reflash always replaces like
 * with like.
 *
 * A device that reports no identity predates identity reporting and is
 * treated as the bundled firmware: outdated devices running it are exactly
 * what the auto-reflash exists for. A reported identity with no matching
 * bundled image (unknown chip, or an image this CLI lacks) counts as custom,
 * refusing the flash.
 *
 * `bundledName` is injectable for tests; production callers omit it.
 */
export function customFirmwareOf(
  ready: {fw?: string | undefined; chip?: string | null | undefined},
  bundledName: string | undefined = bundledNameOf(ready),
): string | undefined {
  if (ready.fw === undefined) return undefined
  return ready.fw === bundledName ? undefined : ready.fw
}
