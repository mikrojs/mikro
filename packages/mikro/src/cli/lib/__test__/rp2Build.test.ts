import {chmodSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as path from 'node:path'

import type {ConfiguredBoard} from '@mikrojs/firmware/boards'
import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import {UserError} from '../errorMessage.ts'
import {rp2BuildSteps, runCmake, runCmakeAsync} from '../rp2Build.ts'

let root: string
let portDir: string

beforeEach(() => {
  root = mkdtempSync(path.join(tmpdir(), 'rp2-build-'))
  portDir = path.join(root, 'ports/rp2')
  mkdirSync(portDir, {recursive: true})
  writeFileSync(path.join(portDir, 'CMakeLists.txt'), '')
})

afterEach(() => {
  vi.unstubAllEnvs()
  vi.restoreAllMocks()
  rmSync(root, {recursive: true, force: true})
})

const board: ConfiguredBoard = {
  key: './pico2w',
  specifier: 'mikro/pico2w',
  name: 'pico2w',
  description: 'Raspberry Pi Pico 2 W',
  chip: 'rp2350',
  picoBoard: 'pico2_w',
  sdkconfig: [],
  nativeModules: [],
  target: './dist-fw/pico2w/full/firmware.json',
  boardDir: '/pkg/dist-fw/pico2w',
  images: [],
}

describe('rp2BuildSteps', () => {
  it('configures ports/rp2 for the board, then builds it', () => {
    const env = {PICO_SDK_PATH: '/sdk'}
    const [configure, build] = rp2BuildSteps('/pkg', board, {env, portDir})
    const buildDir = path.join('/pkg', '.mikro', 'build-fw-pico2w')
    expect(configure).toEqual([
      '-S',
      portDir,
      '-B',
      buildDir,
      '-DPICO_SDK_PATH=/sdk',
      '-DPICO_BOARD=pico2_w',
      '-DMIKROJS_BOARD_NAME=pico2w',
      '-DMIKROJS_BOARD_DESCRIPTION=Raspberry Pi Pico 2 W',
      '-DCMAKE_BUILD_TYPE=MinSizeRel',
    ])
    expect(build?.slice(0, 3)).toEqual(['--build', buildDir, '--parallel'])
  })

  it('passes an empty description for a board without one', () => {
    const {description: _, ...bare} = board
    const [configure] = rp2BuildSteps('/pkg', bare, {env: {PICO_SDK_PATH: '/sdk'}, portDir})
    expect(configure).toContain('-DMIKROJS_BOARD_DESCRIPTION=')
  })

  it('fails outside a checkout of the repository', () => {
    const missing = path.join(root, 'nowhere')
    expect(() =>
      rp2BuildSteps('/pkg', board, {env: {PICO_SDK_PATH: '/sdk'}, portDir: missing}),
    ).toThrow(
      new UserError(
        `pico2w builds from the Mikro.js repository's ports/rp2, and ${missing} does not ` +
          'exist. RP2 boards build only in a checkout of the repository.',
      ),
    )
  })

  it('fails without PICO_SDK_PATH', () => {
    for (const env of [{}, {PICO_SDK_PATH: ''}]) {
      expect(() => rp2BuildSteps('/pkg', board, {env, portDir})).toThrow(
        /pico2w builds with the Pico SDK: set PICO_SDK_PATH/,
      )
    }
  })
})

/** A `cmake` on PATH that logs its arguments and fails `--build` with 3. */
function fakeCmake(): string {
  const bin = path.join(root, 'bin')
  mkdirSync(bin)
  const script = path.join(bin, 'cmake')
  writeFileSync(
    script,
    `#!/bin/sh\necho "$@" >> "${root}/log"\n[ "$1" = "--build" ] && exit 3\nexit 0\n`,
  )
  chmodSync(script, 0o755)
  vi.stubEnv('PATH', bin)
  return path.join(root, 'log')
}

const steps = [['-S', 'src'], ['--build', 'out'], ['--never']]

describe('runCmake', () => {
  it('runs the steps in turn and stops at the first that fails', () => {
    const log = fakeCmake()
    expect(runCmake(steps, 'ignore')).toBe(3)
    expect(readFileSync(log, 'utf8')).toBe('-S src\n--build out\n')
  })

  it('says so when cmake is not on PATH', () => {
    vi.stubEnv('PATH', path.join(root, 'empty'))
    const error = vi.spyOn(console, 'error').mockImplementation(() => {})
    expect(runCmake(steps, 'ignore')).toBe(1)
    expect(error).toHaveBeenCalledWith(
      'Error: cmake is not on PATH. RP2 boards build with CMake and the Pico SDK.',
    )
  })
})

describe('runCmakeAsync', () => {
  it('runs the steps in turn and stops at the first that fails', async () => {
    const log = fakeCmake()
    expect(await runCmakeAsync(steps, 'ignore')).toBe(3)
    expect(readFileSync(log, 'utf8')).toBe('-S src\n--build out\n')
  })

  it('says so when cmake is not on PATH', async () => {
    vi.stubEnv('PATH', path.join(root, 'empty'))
    const error = vi.spyOn(console, 'error').mockImplementation(() => {})
    expect(await runCmakeAsync(steps, 'ignore')).toBe(1)
    expect(error).toHaveBeenCalledWith(
      'Error: cmake is not on PATH. RP2 boards build with CMake and the Pico SDK.',
    )
  })
})
