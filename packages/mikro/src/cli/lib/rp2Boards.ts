import {chipFamily} from '@mikrojs/firmware'

import {bundledBoards} from './boards.ts'
import {mikroCommand, type PkgManager} from './pkgManager.ts'

/** `mikro flash --board <name>` for each bundled RP2 board, padded so the
 *  descriptions line up. RP2 images are per board, so a board in BOOTSEL mode
 *  needs one named. */
export function rp2FlashCommands(pm: PkgManager): {command: string; description?: string}[] {
  const boards = bundledBoards().filter((b) => chipFamily(b.chip) === 'rp2')
  const commands = boards.map((b) => mikroCommand(pm, `flash --board ${b.name}`))
  const width = Math.max(0, ...commands.map((c) => c.length))
  return boards.map((b, i) => ({
    command: b.description ? commands[i]!.padEnd(width) : commands[i]!,
    ...(b.description ? {description: b.description} : {}),
  }))
}

/** rp2FlashCommands as plain lines. */
export function rp2FlashLines(pm: PkgManager): string[] {
  return rp2FlashCommands(pm).map((c) =>
    c.description === undefined ? c.command : `${c.command}  ${c.description}`,
  )
}
