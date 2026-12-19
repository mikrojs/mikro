import {spawn, spawnSync, type StdioOptions} from 'node:child_process'
import {existsSync} from 'node:fs'
import {availableParallelism} from 'node:os'
import * as path from 'node:path'

import type {ConfiguredBoard} from '@mikrojs/firmware/boards'

import {boardBuildDir} from './boards.ts'
import {UserError} from './errorMessage.ts'

/** The RP2 firmware: ports/rp2 of the repository, two levels above this
 *  package (src/cli/lib or dist/cli/lib is three levels down). A published
 *  mikro has none, so RP2 boards build only in a checkout. */
const RP2_PORT_DIR = path.join(import.meta.dirname, '..', '..', '..', '..', '..', 'ports', 'rp2')

/** The two cmake runs that build an RP2 board from ports/rp2 into its build
 *  folder: configure, with the board's Pico SDK board, name and description,
 *  then build. `env` and `portDir` are for tests. */
export function rp2BuildSteps(
  packageDir: string,
  board: ConfiguredBoard,
  {env = process.env, portDir = RP2_PORT_DIR}: {env?: NodeJS.ProcessEnv; portDir?: string} = {},
): string[][] {
  if (!existsSync(path.join(portDir, 'CMakeLists.txt'))) {
    throw new UserError(
      `${board.name} builds from the Mikro.js repository's ports/rp2, and ${portDir} ` +
        'does not exist. RP2 boards build only in a checkout of the repository.',
    )
  }
  const sdk = env.PICO_SDK_PATH
  if (sdk === undefined || sdk === '') {
    throw new UserError(
      `${board.name} builds with the Pico SDK: set PICO_SDK_PATH to its folder ` +
        '(https://github.com/raspberrypi/pico-sdk, with its submodules).',
    )
  }
  const buildDir = boardBuildDir(packageDir, board.key)
  return [
    [
      '-S',
      portDir,
      '-B',
      buildDir,
      `-DPICO_SDK_PATH=${sdk}`,
      `-DPICO_BOARD=${board.picoBoard}`,
      `-DMIKROJS_BOARD_NAME=${board.name}`,
      `-DMIKROJS_BOARD_DESCRIPTION=${board.description ?? ''}`,
      '-DCMAKE_BUILD_TYPE=MinSizeRel',
    ],
    ['--build', buildDir, '--parallel', String(availableParallelism())],
  ]
}

const NO_CMAKE = 'Error: cmake is not on PATH. RP2 boards build with CMake and the Pico SDK.'

/** Run the steps in turn, stopping at the first that fails; its exit code. */
export function runCmake(steps: string[][], stdio: StdioOptions = 'inherit'): number {
  for (const args of steps) {
    const result = spawnSync('cmake', args, {stdio})
    if ((result.error as NodeJS.ErrnoException | undefined)?.code === 'ENOENT') {
      // eslint-disable-next-line no-console
      console.error(NO_CMAKE)
      return 1
    }
    if (result.error) {
      // eslint-disable-next-line no-console
      console.error('Error: cmake could not be run:', result.error)
      return 1
    }
    if (result.status !== 0) return result.status ?? 1
  }
  return 0
}

/** runCmake without blocking, so several builds can run at once. */
export async function runCmakeAsync(steps: string[][], stdio: StdioOptions): Promise<number> {
  for (const args of steps) {
    const code = await new Promise<number>((resolve) => {
      spawn('cmake', args, {stdio})
        .on('error', (error: NodeJS.ErrnoException) => {
          // eslint-disable-next-line no-console
          if (error.code === 'ENOENT') console.error(NO_CMAKE)
          // eslint-disable-next-line no-console
          else console.error('Error: cmake could not be run:', error)
          resolve(1)
        })
        .on('close', (code) => resolve(code ?? 1))
    })
    if (code !== 0) return code
  }
  return 0
}
