import {mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as path from 'node:path'

import {afterEach, beforeEach, describe, expect, it} from 'vitest'

import {imageFiles, rp2ImageChip, writeBoardImages} from '../fwImage.ts'

let root: string

beforeEach(() => {
  root = mkdtempSync(path.join(tmpdir(), 'fw-image-'))
})

afterEach(() => {
  rmSync(root, {recursive: true, force: true})
})

function write(file: string, content: string) {
  mkdirSync(path.dirname(file), {recursive: true})
  writeFileSync(file, content)
}

const FIRMWARE_JSON = `${JSON.stringify({
  name: 'pico2w',
  chip: 'rp2350',
  version: '1.0.0',
  features: ['wifi', 'ble', 'i2s'],
})}\n`

/** What the RP2 cmake build leaves in its build folder, besides objects. */
function rp2Build(): string {
  const dir = path.join(root, '.mikro/build-fw-pico2w')
  write(path.join(dir, 'firmware.json'), FIRMWARE_JSON)
  write(path.join(dir, 'mikrojs_rp2.uf2'), 'uf2')
  write(path.join(dir, 'mikrojs_rp2.elf'), 'elf')
  write(path.join(dir, 'licenses/mikrojs.txt'), 'MIT')
  write(path.join(dir, 'licenses/lwip.txt'), 'BSD')
  return dir
}

describe('rp2ImageChip', () => {
  it("is the chip of an RP2 image's firmware.json", () => {
    const dir = rp2Build()
    expect(rp2ImageChip(dir)).toBe('rp2350')
  })

  it('is undefined for an ESP32 image or a folder without firmware.json', () => {
    write(
      path.join(root, 'esp/firmware.json'),
      JSON.stringify({name: 'esp32c6-generic', chip: 'esp32c6', version: '1.0.0', features: []}),
    )
    expect(rp2ImageChip(path.join(root, 'esp'))).toBeUndefined()
    expect(rp2ImageChip(path.join(root, 'none'))).toBeUndefined()
  })
})

describe('writeBoardImages', () => {
  it('copies an RP2 build as mikrojs.uf2, firmware.json and its licences', async () => {
    const build = rp2Build()
    const boardDir = path.join(root, 'dist-fw/pico2w')
    write(path.join(boardDir, 'full/stale.txt'), 'old')

    await writeBoardImages({boardDir}, build, [])

    const full = path.join(boardDir, 'full')
    expect(readdirSync(full).sort()).toEqual(['firmware.json', 'licenses', 'mikrojs.uf2'])
    expect(readFileSync(path.join(full, 'mikrojs.uf2'), 'utf8')).toBe('uf2')
    expect(readFileSync(path.join(full, 'firmware.json'), 'utf8')).toBe(FIRMWARE_JSON)
    expect(await imageFiles(full)).toEqual([
      'firmware.json',
      'mikrojs.uf2',
      path.join('licenses', 'lwip.txt'),
      path.join('licenses', 'mikrojs.txt'),
    ])
  })
})

describe('imageFiles', () => {
  it('lists an RP2 image without licences as firmware.json and the UF2', async () => {
    const dir = path.join(root, 'image')
    write(path.join(dir, 'firmware.json'), FIRMWARE_JSON)
    write(path.join(dir, 'mikrojs.uf2'), 'uf2')
    expect(await imageFiles(dir)).toEqual(['firmware.json', 'mikrojs.uf2'])
  })
})
