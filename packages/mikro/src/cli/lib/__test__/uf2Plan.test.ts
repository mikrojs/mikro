import {mkdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as path from 'node:path'

import {afterAll, beforeEach, describe, expect, it, vi} from 'vitest'

import type {BoardInfo} from '../boards.ts'
import {flashFirmware, resolveFlashPlan, resolveUf2Plan, type Uf2Plan} from '../flashFirmware.ts'

const root = mkdtempSync(path.join(tmpdir(), 'mikro-uf2-plan-'))
afterAll(() => rmSync(root, {recursive: true, force: true}))

/** An image folder with the UF2 in it. */
function rp2Image(name: string): string {
  const dir = path.join(root, name, 'full')
  mkdirSync(dir, {recursive: true})
  writeFileSync(path.join(dir, 'mikrojs.uf2'), '')
  return dir
}

const bundled = vi.hoisted(() => ({boards: [] as BoardInfo[], installed: [] as BoardInfo[]}))
vi.mock('../boards.ts', () => ({
  bundledBoards: () => bundled.boards,
  discoverBoards: async () => ({boards: bundled.installed, problems: []}),
  onGenericImage: () => undefined,
  staleImage: () => undefined,
}))

// An RP2 flash never resolves esptool
const esptool = vi.hoisted(() => ({resolved: 0}))
vi.mock('@mikrojs/esptool', () => ({
  getEsptoolPath: async () => {
    esptool.resolved++
    return '/nonexistent/esptool'
  },
}))

// `--from` without the network: the download is the folder in `downloaded.dir`
const downloaded = vi.hoisted(() => ({dir: ''}))
vi.mock('../firmware.ts', () => ({resolveFrom: async () => downloaded.dir}))

/** An extracted archive, as mikro fw pack writes it for `chip`. */
function archive(name: string, chip: string): string {
  const dir = path.join(root, 'archives', name)
  mkdirSync(dir, {recursive: true})
  writeFileSync(
    path.join(dir, 'firmware.json'),
    JSON.stringify({name, chip, version: '0.21.0', features: []}),
  )
  if (chip.startsWith('rp')) writeFileSync(path.join(dir, 'mikrojs.uf2'), '')
  return dir
}

const uf2Flash = vi.hoisted(() => ({calls: [] as unknown[]}))
vi.mock('../uf2Flash.ts', () => ({
  flashUf2: async (opts: unknown) => void uf2Flash.calls.push(opts),
}))

const features = ['wifi', 'ble']
beforeEach(() => {
  esptool.resolved = 0
  uf2Flash.calls = []
  bundled.installed = []
  bundled.boards = [
    {name: 'esp32c6-generic', chip: 'esp32c6', bundled: true},
    {name: 'pico2', chip: 'rp2350', bundled: true, dir: rp2Image('pico2')},
    {
      name: 'pico2w',
      chip: 'rp2350',
      description: 'Raspberry Pi Pico 2 W',
      bundled: true,
      dir: rp2Image('pico2w'),
      features,
    },
  ]
})

const rp2Device = {port: '/dev/cu.usbmodem1', deviceChip: 'rp2350'}

function uf2(plan: unknown): Uf2Plan {
  expect(plan).toMatchObject({kind: 'uf2'})
  return plan as Uf2Plan
}

describe('resolveFlashPlan for an RP2 device', () => {
  it('keeps the bundled board the device reports, without esptool', async () => {
    const plan = uf2(await resolveFlashPlan({...rp2Device, deviceFw: 'pico2w'}))
    expect(plan).toEqual({
      kind: 'uf2',
      uf2: path.join(root, 'pico2w', 'full', 'mikrojs.uf2'),
      image: 'bundled',
      board: {name: 'pico2w', source: 'device'},
      warnings: [],
      port: '/dev/cu.usbmodem1',
    })
    expect(esptool.resolved).toBe(0)
  })

  it('takes --board over the board the device reports, and says so', async () => {
    const plan = uf2(await resolveFlashPlan({...rp2Device, deviceFw: 'pico2w', board: 'pico2'}))
    expect(plan.board).toEqual({name: 'pico2', source: 'flag'})
    expect(plan.warnings).toEqual(['The device runs pico2w, which this replaces with pico2.'])
  })

  it('needs --board for a dev build or other firmware, listing the boards', async () => {
    const plan = resolveFlashPlan({...rp2Device, deviceFw: '@mikrojs/firmware-rp2-dev'})
    await expect(plan).rejects.toThrow(
      /Cannot tell which rp2350 board .*firmware-rp2-dev.*--board pico2.*--board pico2w +Raspberry Pi Pico 2 W/s,
    )
  })

  it('lists the RP2 boards, not a generic one, when no installed board is for it', async () => {
    bundled.installed = [
      {name: '@acme/c6', chip: 'esp32c6', specifier: '@acme/c6'},
      {name: '@acme/s3', chip: 'esp32s3', specifier: '@acme/s3'},
    ]
    const error = (await resolveFlashPlan(rp2Device).catch((err: unknown) => err)) as Error
    expect(error.message).toMatch(
      /None of the installed boards is for the rp2350.*--board pico2\b/s,
    )
    expect(error.message).not.toContain('rp2350-generic')
  })

  it('refuses an ESP32 board for it', async () => {
    await expect(resolveFlashPlan({...rp2Device, board: 'esp32c6-generic'})).rejects.toThrow(
      /esp32c6-generic is an esp32c6 board; the device on \/dev\/cu.usbmodem1 is an rp2350/,
    )
  })

  it('refuses esptool-only flags', async () => {
    await expect(
      resolveFlashPlan({...rp2Device, deviceFw: 'pico2w', esptoolOnly: ['--baud']}),
    ).rejects.toThrow(/--baud is for esptool, and pico2w is an RP2 image/)
  })

  it('flashes the UF2 of an RP2 archive from --from', async () => {
    downloaded.dir = archive('acme-pico', 'rp2350')
    const plan = uf2(await resolveFlashPlan({...rp2Device, from: 'https://x/fw.tar.gz'}))
    expect(plan).toEqual({
      kind: 'uf2',
      uf2: path.join(downloaded.dir, 'mikrojs.uf2'),
      image: 'from',
      name: 'acme-pico',
      warnings: [],
      port: rp2Device.port,
    })
    expect(esptool.resolved).toBe(0)
  })

  it('refuses an ESP32 archive from --from', async () => {
    downloaded.dir = archive('acme-c6', 'esp32c6')
    await expect(resolveFlashPlan({...rp2Device, from: 'https://x/fw.tar.gz'})).rejects.toThrow(
      /is not RP2 firmware, and the device on \/dev\/cu.usbmodem1 is an rp2350/,
    )
  })

  it('takes the full image for --features full, as fw build --flash asks', async () => {
    const plan = uf2(await resolveFlashPlan({...rp2Device, board: 'pico2w', features: ['full']}))
    expect(plan.uf2).toBe(path.join(root, 'pico2w', 'full', 'mikrojs.uf2'))
  })

  it('says how to get an image when the board has none', async () => {
    bundled.boards = bundled.boards.map((b) => ({...b, dir: undefined}))
    await expect(resolveFlashPlan({...rp2Device, board: 'pico2w'})).rejects.toThrow(
      /No bundled firmware for pico2w/,
    )
  })
})

describe('resolveFlashPlan with an RP2 board named', () => {
  it('flashes an RP2 archive when no ESP32 answers on the port', async () => {
    downloaded.dir = archive('acme-pico', 'rp2350')
    const plan = uf2(await resolveFlashPlan({port: '/dev/cu.other', from: 'https://x/fw.tar.gz'}))
    expect(plan.uf2).toBe(path.join(downloaded.dir, 'mikrojs.uf2'))
    expect(plan.port).toBeUndefined()
  })

  it('leaves a device of another chip alone: the board is in BOOTSEL mode', async () => {
    const plan = uf2(
      await resolveFlashPlan({port: '/dev/cu.esp', deviceChip: 'esp32c6', board: 'pico2w'}),
    )
    expect(plan.port).toBeUndefined()
    expect(esptool.resolved).toBe(0)
  })

  it('flashes an RP2 build folder as it is', async () => {
    const build = path.join(root, 'build')
    mkdirSync(build, {recursive: true})
    writeFileSync(path.join(build, 'mikrojs_rp2.uf2'), '')
    const plan = uf2(await resolveFlashPlan({...rp2Device, buildDir: build}))
    expect(plan).toMatchObject({
      uf2: path.join(build, 'mikrojs_rp2.uf2'),
      image: 'build-dir',
      port: rp2Device.port,
    })
  })
})

describe('resolveUf2Plan without a serial port', () => {
  it('plans the RP2 board --board or the config names', async () => {
    expect(uf2(await resolveUf2Plan({board: 'pico2w'})).board?.name).toBe('pico2w')
    expect(uf2(await resolveUf2Plan({configBoard: 'pico2'})).board).toEqual({
      name: 'pico2',
      source: 'config',
    })
  })

  it('flashes an RP2 archive from --from to the board in BOOTSEL mode', async () => {
    downloaded.dir = archive('acme-pico', 'rp2350')
    const plan = uf2(await resolveUf2Plan({from: 'https://x/fw.tar.gz'}))
    expect(plan.image).toBe('from')
    expect(plan.port).toBeUndefined()
  })

  it('words its errors without a port', async () => {
    const error = await resolveUf2Plan({chip: 'rp2350', board: 'esp32c6-generic'}).catch(
      (err: unknown) => err as Error,
    )
    expect((error as Error).message).toMatch(
      /^esp32c6-generic is an esp32c6 board; the device is an rp2350\./,
    )
  })

  it('is no plan for an ESP32 board or none, and an error for an unknown one', async () => {
    expect(await resolveUf2Plan({board: 'esp32c6-generic'})).toBeUndefined()
    expect(await resolveUf2Plan({})).toBeUndefined()
    await expect(resolveUf2Plan({board: 'pico9'})).rejects.toThrow(/Unknown board 'pico9'/)
  })
})

describe('resolveUf2Plan with a BOOTSEL drive and no serial port', () => {
  const bootselDrives = ['/Volumes/RP2350']

  it('offers the bundled RP2 boards to an interactive run', async () => {
    const choice = await resolveUf2Plan({bootselDrives, pickBoard: true})
    expect(choice).toMatchObject({
      choose: [{name: 'pico2'}, {name: 'pico2w'}],
      drive: '/Volumes/RP2350',
    })
  })

  it('plans the board picked without a port', async () => {
    const plan = uf2(await resolveUf2Plan({bootselDrives, board: 'pico2w', boardSource: 'picked'}))
    expect(plan.board).toEqual({name: 'pico2w', source: 'picked'})
    expect(plan.port).toBeUndefined()
  })

  it('asks a headless run to name the board, listing them', async () => {
    await expect(resolveUf2Plan({bootselDrives})).rejects.toThrow(
      /^The RP2350 in BOOTSEL mode at \/Volumes\/RP2350 cannot say which board it is\. Name it with one of:\n.*--board pico2\b.*--board pico2w +Raspberry Pi Pico 2 W/s,
    )
  })

  it('refuses several drives before asking or flashing', async () => {
    const two = ['/Volumes/RP2350', '/Volumes/RP2350 1']
    const refusal = /^Several RP2350 drives are mounted \(\/Volumes\/RP2350, \/Volumes\/RP2350 1\)/
    await expect(resolveUf2Plan({bootselDrives: two, pickBoard: true})).rejects.toThrow(refusal)
    await expect(resolveUf2Plan({bootselDrives: two, board: 'pico2w'})).rejects.toThrow(refusal)
  })

  it('is no plan for an ESP32 board: the drive is not the device it names', async () => {
    expect(await resolveUf2Plan({bootselDrives, board: 'esp32c6-generic'})).toBeUndefined()
  })
})

describe('flashFirmware on an RP2 board', () => {
  it('writes the UF2 of the board the device runs', async () => {
    await flashFirmware({...rp2Device, deviceFw: 'pico2w', deviceFeatures: features})
    expect(uf2Flash.calls).toMatchObject([
      {uf2: path.join(root, 'pico2w', 'full', 'mikrojs.uf2'), port: rp2Device.port},
    ])
    expect(esptool.resolved).toBe(0)
  })
})
