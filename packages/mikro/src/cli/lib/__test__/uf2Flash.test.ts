import {chmodSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as path from 'node:path'

import {afterEach, describe, expect, it} from 'vitest'

import {
  bootselParents,
  type Clock,
  findBootselDrives,
  findPicotool,
  flashUf2,
  isMikroRp2Usb,
  type Uf2Env,
  waitForBoardPort,
} from '../uf2Flash.ts'

/** A clock that moves on by each sleep, so timeouts pass at once. */
function fakeClock(): Clock {
  let now = 0
  return {now: () => now, sleep: async (ms) => void (now += ms)}
}

function enoent(file: string): Error {
  return Object.assign(new Error(`ENOENT: ${file}`), {code: 'ENOENT'})
}

/** A filesystem of `files` (path to content); folders are what they hold. */
function fakeFs(files: Record<string, string>) {
  return {
    readdir: async (dir: string) => {
      const names = Object.keys(files)
        .filter((f) => f.startsWith(dir + '/'))
        .map((f) => f.slice(dir.length + 1).split('/')[0]!)
      if (names.length === 0) throw enoent(dir)
      return [...new Set(names)]
    },
    readFile: async (file: string) => {
      if (!(file in files)) throw enoent(file)
      return files[file]!
    },
  }
}

describe('isMikroRp2Usb', () => {
  it("takes Mikro.js's RP2350 id, not a Debug Probe's or an RP2040's", () => {
    expect(isMikroRp2Usb({vendorId: '2E8A', productId: '0009'})).toBe(true)
    expect(isMikroRp2Usb({vendorId: '2e8a', productId: '000c'})).toBe(false)
    expect(isMikroRp2Usb({vendorId: '2e8a', productId: '0005'})).toBe(false)
    expect(isMikroRp2Usb({vendorId: '303a', productId: '0009'})).toBe(false)
    expect(isMikroRp2Usb({})).toBe(false)
  })
})

const INFO = 'UF2 Bootloader v1.0\nModel: Raspberry Pi RP2\nBoard-ID: RP2350\n'

describe('bootselParents', () => {
  it('is /Volumes on macOS and the user media folders on Linux', () => {
    expect(bootselParents('darwin', 'ada')).toEqual(['/Volumes'])
    expect(bootselParents('linux', 'ada')).toEqual(['/media/ada', '/run/media/ada'])
  })
})

describe('findBootselDrives', () => {
  it('finds RP2350 drives whose INFO_UF2.TXT names the chip', async () => {
    const fs = fakeFs({
      '/Volumes/RP2350/INFO_UF2.TXT': INFO,
      '/Volumes/RP2350 1/INFO_UF2.TXT': INFO,
      '/Volumes/Macintosh HD/x': '',
      // An RP2040's drive, and a folder named like a drive that is not one
      '/Volumes/RPI-RP2/INFO_UF2.TXT': 'Board-ID: RPI-RP2\n',
      '/Volumes/RP2350-backup/notes.txt': '',
    })
    expect(await findBootselDrives(['/Volumes'], fs)).toEqual([
      '/Volumes/RP2350',
      '/Volumes/RP2350 1',
    ])
  })

  it('skips parents that do not exist', async () => {
    const fs = fakeFs({'/run/media/ada/RP2350/INFO_UF2.TXT': INFO})
    expect(await findBootselDrives(['/media/ada', '/run/media/ada'], fs)).toEqual([
      '/run/media/ada/RP2350',
    ])
  })

  it('passes on errors other than a missing folder', async () => {
    const fs = {
      ...fakeFs({}),
      readdir: async () => Promise.reject(new Error('EACCES: /Volumes')),
    }
    await expect(findBootselDrives(['/Volumes'], fs)).rejects.toThrow(/EACCES/)
  })
})

describe('findPicotool', () => {
  let dir = ''
  afterEach(() => rmSync(dir, {recursive: true, force: true}))

  it('finds an executable picotool on PATH, and nothing else', async () => {
    dir = mkdtempSync(path.join(tmpdir(), 'mikro-picotool-'))
    const tool = path.join(dir, 'picotool')
    writeFileSync(tool, '')
    expect(await findPicotool(dir)).toBeUndefined()
    chmodSync(tool, 0o755)
    expect(await findPicotool(['', '/nonexistent', dir].join(path.delimiter))).toBe(tool)
  })
})

/** What `promise` fails with. */
function failure(promise: Promise<unknown>): Promise<Error> {
  return promise.then(
    () => Promise.reject(new Error('expected a failure')),
    (err: unknown) => err as Error,
  )
}

/** An env where `drives` are mounted, and `afterTouch` mount once the board
 *  on the touched port reboots. Records what flashUf2 does. */
function env(opts: {
  drives?: string[]
  afterTouch?: string[]
  picotool?: string
  picotoolFails?: boolean
  touchError?: Error
}) {
  let drives = opts.drives ?? []
  const calls: string[] = []
  const written: string[] = []
  const e: Uf2Env = {
    findDrives: async () => drives,
    findPicotool: async () => opts.picotool,
    listPorts: async () => [{path: '/dev/cu.usbmodem1', serialNumber: 'E6614C311B2F4A2B'}],
    touch: async (port) => {
      calls.push(`touch ${port}`)
      if (opts.touchError) return opts.touchError
      drives = [...drives, ...(opts.afterTouch ?? [])]
      return undefined
    },
    writeFile: async (file) => void written.push(file),
    readFile: async () => new Uint8Array([1, 2, 3]),
    run: async (command, args) => {
      calls.push([command, ...args].join(' '))
      if (opts.picotoolFails)
        throw new Error('picotool load failed:\nNo accessible RP-series devices')
    },
    clock: fakeClock(),
  }
  return {env: e, calls, written}
}

describe('flashUf2', () => {
  const uf2 = '/mikro/dist-fw/pico2w/full/mikrojs.uf2'

  it('copies the image to the drive of a board in BOOTSEL mode', async () => {
    const t = env({drives: ['/Volumes/RP2350'], picotool: '/bin/picotool'})
    expect(await flashUf2({uf2}, t.env)).toEqual({via: 'drive', drive: '/Volumes/RP2350'})
    expect(t.written).toEqual(['/Volumes/RP2350/mikrojs.uf2'])
    expect(t.calls).toEqual([])
  })

  it('refuses to pick one of several mounted drives', async () => {
    const t = env({drives: ['/Volumes/RP2350', '/Volumes/RP2350 1']})
    await expect(flashUf2({uf2}, t.env)).rejects.toThrow(/Several RP2350 drives/)
  })

  it('loads a running board with picotool, picked by its serial number', async () => {
    const t = env({picotool: '/bin/picotool'})
    expect(await flashUf2({uf2, port: '/dev/cu.usbmodem1'}, t.env)).toEqual({via: 'picotool'})
    expect(t.calls).toEqual([`/bin/picotool load -x ${uf2} -f --ser E6614C311B2F4A2B`])
  })

  it('lets picotool find a board when there is no drive and no port', async () => {
    const t = env({picotool: '/bin/picotool'})
    await flashUf2({uf2}, t.env)
    expect(t.calls).toEqual([`/bin/picotool load -x ${uf2} -f`])
  })

  it('without picotool, reboots a running board into BOOTSEL and copies to its new drive', async () => {
    // Another board's drive is mounted already: the image goes to the new one
    const t = env({drives: ['/Volumes/RP2350'], afterTouch: ['/Volumes/RP2350 1']})
    expect(await flashUf2({uf2, port: '/dev/cu.usbmodem1'}, t.env)).toEqual({
      via: 'drive',
      drive: '/Volumes/RP2350 1',
    })
    expect(t.calls).toEqual(['touch /dev/cu.usbmodem1'])
    expect(t.written).toEqual(['/Volumes/RP2350 1/mikrojs.uf2'])
  })

  it('falls back to the drive copy when picotool fails on a running board', async () => {
    const t = env({picotool: '/bin/picotool', picotoolFails: true, afterTouch: ['/Volumes/RP2350']})
    expect(await flashUf2({uf2, port: '/dev/cu.usbmodem1'}, t.env)).toEqual({
      via: 'drive',
      drive: '/Volumes/RP2350',
    })
    expect(t.calls).toEqual([
      `/bin/picotool load -x ${uf2} -f --ser E6614C311B2F4A2B`,
      'touch /dev/cu.usbmodem1',
    ])
  })

  it("keeps picotool's failure when the drive copy fails too", async () => {
    const noDrive = env({picotool: '/bin/picotool', picotoolFails: true})
    const error = await failure(flashUf2({uf2, port: '/dev/cu.usbmodem1'}, noDrive.env))
    expect(error.message).toMatch(/mounted no RP2350 drive.*Hold the BOOTSEL button/)
    expect(error.message).not.toMatch(/install picotool/)
    expect((error.cause as Error).message).toMatch(/No accessible RP-series devices/)

    const busy = env({
      picotool: '/bin/picotool',
      picotoolFails: true,
      touchError: new Error('busy'),
    })
    const touchError = await failure(flashUf2({uf2, port: '/dev/cu.usbmodem1'}, busy.env))
    expect(touchError.message).toMatch(/Cannot open \/dev\/cu.usbmodem1 .*busy/)
    expect((touchError.cause as Error).message).toMatch(/No accessible RP-series devices/)
  })

  it('without a port, passes on what picotool failed with', async () => {
    const t = env({picotool: '/bin/picotool', picotoolFails: true})
    await expect(flashUf2({uf2}, t.env)).rejects.toThrow(/No accessible RP-series devices/)
    expect(t.calls).toEqual([`/bin/picotool load -x ${uf2} -f`])
  })

  it('says when the port to reboot does not open', async () => {
    const t = env({touchError: new Error('Resource busy')})
    const error = await failure(flashUf2({uf2, port: '/dev/cu.usbmodem1'}, t.env))
    expect(error.message).toBe('Cannot open /dev/cu.usbmodem1 to reboot the board')
    expect((error.cause as Error).message).toBe('Resource busy')
    expect(t.written).toEqual([])
  })

  it('names picotool and the BOOTSEL button when no drive appears', async () => {
    const t = env({})
    await expect(flashUf2({uf2, port: '/dev/cu.usbmodem1'}, t.env)).rejects.toThrow(
      /mounted no RP2350 drive.*Hold the BOOTSEL button.*picotool/s,
    )
    await expect(flashUf2({uf2}, env({}).env)).rejects.toThrow(/No RP2350 in BOOTSEL mode/)
  })
})

describe('waitForBoardPort', () => {
  it('finds the board by its serial number, else the first new port', async () => {
    const ports = [
      {path: '/dev/cu.old', serialNumber: 'A'},
      {path: '/dev/cu.usbmodem2', serialNumber: 'E661'},
    ]
    const e = {listPorts: async () => ports, clock: fakeClock()}
    expect(await waitForBoardPort({serial: 'E661', before: []}, e)).toBe('/dev/cu.usbmodem2')
    expect(await waitForBoardPort({before: ['/dev/cu.old']}, e)).toBe('/dev/cu.usbmodem2')
    expect(await waitForBoardPort({serial: 'B', before: []}, e)).toBeUndefined()
  })
})
