import {constants} from 'node:fs'
import * as fs from 'node:fs/promises'
import * as os from 'node:os'
import * as path from 'node:path'
import {setTimeout as sleep} from 'node:timers/promises'

import {lastValueFrom} from 'rxjs'
import {SerialPort} from 'serialport'

import {UserError} from './errorMessage.ts'
import {ospawn} from './ospawn.ts'

/** Raspberry Pi's USB vendor id. */
const RASPBERRY_PI_VID = 0x2e8a
/** The product ids of Mikro.js RP2 firmware (ports/rp2/usb/usb_descriptors.c):
 *  the Pico SDK's RP2350 serial id; a later Mikro.js product id gets added here. */
const MIKROJS_RP2_PIDS = [0x0009]

/** A serial port of an RP2 board on Mikro.js firmware (or the Pico SDK's
 *  RP2350 USB serial), not a Debug Probe or an RP2040, which share the vendor id. */
export function isMikroRp2Usb(port: {
  vendorId?: string | undefined
  productId?: string | undefined
}): boolean {
  const id = (hex: string | undefined) => (hex === undefined ? undefined : parseInt(hex, 16))
  const pid = id(port.productId)
  return (
    id(port.vendorId) === RASPBERRY_PI_VID && pid !== undefined && MIKROJS_RP2_PIDS.includes(pid)
  )
}

/** `promise`'s value, or `fallback` when it fails because the path is missing. */
function unlessMissing<T>(promise: Promise<T>, fallback: T): Promise<T> {
  return promise.catch((err: unknown) => {
    if ((err as NodeJS.ErrnoException).code === 'ENOENT') return fallback
    throw err
  })
}

/** How long a board rebooted into BOOTSEL has to mount its drive. */
const DRIVE_TIMEOUT_MS = 10_000
/** How long a flashed board has to come back as a serial port. */
const PORT_TIMEOUT_MS = 15_000
const POLL_MS = 250

export interface Clock {
  now(): number
  sleep(ms: number): Promise<void>
}

const realClock: Clock = {now: () => Date.now(), sleep: (ms) => sleep(ms)}

/** Call `check` until it returns a value or `timeoutMs` has passed. */
async function poll<T>(
  check: () => Promise<T | undefined>,
  timeoutMs: number,
  clock: Clock = realClock,
): Promise<T | undefined> {
  const end = clock.now() + timeoutMs
  for (;;) {
    const value = await check()
    if (value !== undefined || clock.now() >= end) return value
    await clock.sleep(POLL_MS)
  }
}

/** The folders an RP2350's BOOTSEL drive mounts in. */
export function bootselParents(
  platform: NodeJS.Platform = process.platform,
  user: string = os.userInfo().username,
): string[] {
  return platform === 'darwin' ? ['/Volumes'] : [`/media/${user}`, `/run/media/${user}`]
}

interface DriveFs {
  readdir(dir: string): Promise<string[]>
  readFile(file: string, encoding: 'utf8'): Promise<string>
}

/** The mounted RP2350 BOOTSEL drives: folders named RP2350 (macOS adds " 1"
 *  for a second one) whose INFO_UF2.TXT names the chip. */
export async function findBootselDrives(
  parents: string[] = bootselParents(),
  fsx: DriveFs = fs,
): Promise<string[]> {
  const drives: string[] = []
  for (const parent of parents) {
    const names = await unlessMissing(fsx.readdir(parent), [] as string[])
    for (const name of names.filter((n) => n.startsWith('RP2350')).sort()) {
      const drive = path.join(parent, name)
      const info = await unlessMissing(fsx.readFile(path.join(drive, 'INFO_UF2.TXT'), 'utf8'), '')
      if (info.includes('RP2350')) drives.push(drive)
    }
  }
  return drives
}

/** picotool on PATH, else undefined. */
export async function findPicotool(
  searchPath: string = process.env.PATH ?? '',
): Promise<string | undefined> {
  for (const dir of searchPath.split(path.delimiter)) {
    if (dir === '') continue
    const file = path.join(dir, 'picotool')
    const found = await fs.access(file, constants.X_OK).then(
      () => true,
      () => false,
    )
    if (found) return file
  }
  return undefined
}

/** `picotool load`: `-x` starts the image; `-f` reboots a running board into
 *  BOOTSEL through the firmware's reset interface, `--ser` picks the board by
 *  its USB serial number, the chip id both the firmware and BOOTSEL report.
 *  Device options are accepted only after the file name. */
function picotoolLoadArgs(uf2: string, serial?: string): string[] {
  return ['load', '-x', uf2, '-f', ...(serial === undefined ? [] : ['--ser', serial])]
}

/** `picotool erase` of the whole flash, as picotoolLoadArgs picks the board. */
export function picotoolEraseArgs(serial?: string): string[] {
  return ['erase', '-a', '-f', ...(serial === undefined ? [] : ['--ser', serial])]
}

/** Open `port` at 1200 baud and close it: the RP2 firmware then reboots into
 *  BOOTSEL. The error when the port does not open. */
function touch1200(port: string): Promise<Error | undefined> {
  return new Promise((resolve) => {
    const serial = new SerialPort({path: port, baudRate: 1200, autoOpen: false})
    serial.open((err) => {
      if (err) {
        resolve(err)
        return
      }
      // The board may be gone before the close: that is the reboot
      serial.close(() => resolve(undefined))
    })
  })
}

/** Run a tool to the end; its output is in the error when it fails. */
async function runTool(command: string, args: string[], signal?: AbortSignal): Promise<void> {
  const final = await lastValueFrom(ospawn(command, args, {signal}))
  if (signal?.aborted) throw new Error(`${path.basename(command)} aborted`)
  if (final.error === undefined) return
  const output = final.output.map((o) => new TextDecoder().decode(o.output)).join('')
  throw new UserError(`${path.basename(command)} ${args[0]} failed:\n${output.trim()}`, {
    cause: final.error,
  })
}

/** Ports of USB serial devices, as `useDevices` lists them. */
export async function listPorts(): Promise<{path: string; serialNumber?: string}[]> {
  return (await SerialPort.list()).filter((p) => p.serialNumber)
}

/** What flashUf2 reaches the system through, injectable for tests. */
export interface Uf2Env {
  findDrives(): Promise<string[]>
  findPicotool(): Promise<string | undefined>
  listPorts(): Promise<{path: string; serialNumber?: string}[]>
  touch(port: string): Promise<Error | undefined>
  writeFile(file: string, data: Uint8Array): Promise<void>
  readFile(file: string): Promise<Uint8Array>
  run(command: string, args: string[], signal?: AbortSignal): Promise<void>
  clock: Clock
}

const realEnv: Uf2Env = {
  findDrives: () => findBootselDrives(),
  findPicotool: () => findPicotool(),
  listPorts,
  touch: touch1200,
  writeFile: (file, data) => fs.writeFile(file, data),
  readFile: (file) => fs.readFile(file),
  run: runTool,
  clock: realClock,
}

interface Uf2FlashOptions {
  uf2: string
  /** The serial port of the running RP2 board to flash. None for a board in
   *  BOOTSEL mode, or when the port is another device. */
  port?: string
  signal?: AbortSignal
  onProgress?: (message: string) => void
}

/** How flashUf2 wrote the image. */
export type Uf2Method = {via: 'drive'; drive: string} | {via: 'picotool'}

const BOOTSEL_HINT = 'Hold the BOOTSEL button while plugging the board in and run this again'
const PICOTOOL_HINT =
  'or install picotool (https://github.com/raspberrypi/picotool), which reboots a running ' +
  'board into BOOTSEL by itself'

/**
 * Write `uf2` to an RP2350. A board already in BOOTSEL mode (no `port`) takes
 * it on its drive. A running board goes through picotool when it is on PATH;
 * without picotool, or when it fails, a 1200-baud touch reboots it into BOOTSEL
 * and the image is copied to the drive it mounts. Either way the board starts
 * the image once it is written.
 */
export async function flashUf2(opts: Uf2FlashOptions, env: Uf2Env = realEnv): Promise<Uf2Method> {
  const {uf2, port, signal, onProgress} = opts
  const before = await env.findDrives()
  if (port === undefined && before.length === 1) return copyTo(before[0]!, opts, env)
  if (port === undefined && before.length > 1) {
    throw new UserError(
      `Several RP2350 drives are mounted (${before.join(', ')}). Unplug all but the board to flash.`,
    )
  }
  const serial =
    port === undefined
      ? undefined
      : (await env.listPorts()).find((p) => p.path === port)?.serialNumber
  const picotool = await env.findPicotool()
  // picotool's failure, kept as the cause when the drive copy fails too
  let picotoolError: unknown
  if (picotool !== undefined) {
    onProgress?.(`Writing ${path.basename(uf2)} with picotool…`)
    picotoolError = await env.run(picotool, picotoolLoadArgs(uf2, serial), signal).then(
      () => undefined,
      (err: unknown) => err ?? new Error('picotool failed'),
    )
    if (picotoolError === undefined) return {via: 'picotool'}
    if (port === undefined || signal?.aborted) throw picotoolError
  }
  if (port === undefined) {
    throw new UserError(`No RP2350 in BOOTSEL mode found. ${BOOTSEL_HINT}, ${PICOTOOL_HINT}.`)
  }

  onProgress?.(
    picotoolError === undefined
      ? `Rebooting the board on ${port} into BOOTSEL mode…`
      : `picotool failed; rebooting the board on ${port} into BOOTSEL mode instead…`,
  )
  const error = await env.touch(port)
  if (error) {
    throw picotoolError === undefined
      ? new UserError(`Cannot open ${port} to reboot the board`, {cause: error})
      : new UserError(
          `Cannot open ${port} to reboot the board (${error.message}), and before that`,
          {cause: picotoolError},
        )
  }
  // A new drive: one mounted before is another board's
  const drive = await poll(
    async () => (await env.findDrives()).find((d) => !before.includes(d)),
    DRIVE_TIMEOUT_MS,
    env.clock,
  )
  if (drive === undefined) {
    const message = `The board on ${port} mounted no RP2350 drive. ${BOOTSEL_HINT}`
    throw picotoolError === undefined
      ? new UserError(`${message}, ${PICOTOOL_HINT}.`)
      : new UserError(`${message}. Before that`, {cause: picotoolError})
  }
  return copyTo(drive, opts, env)
}

async function copyTo(drive: string, opts: Uf2FlashOptions, env: Uf2Env): Promise<Uf2Method> {
  opts.onProgress?.(`Copying ${path.basename(opts.uf2)} to ${drive}…`)
  // The data alone: a copy on macOS adds extended attributes, which the drive rejects
  await env.writeFile(path.join(drive, path.basename(opts.uf2)), await env.readFile(opts.uf2))
  return {via: 'drive', drive}
}

/**
 * The serial port a flashed board comes back on: the one with its USB serial
 * number, else the first that wasn't there before the flash (`before`).
 * Undefined when none comes back in time.
 */
export async function waitForBoardPort(
  opts: {serial?: string; before: string[]},
  env: Pick<Uf2Env, 'listPorts' | 'clock'> = realEnv,
): Promise<string | undefined> {
  const {serial, before} = opts
  return poll(
    async () => {
      const ports = await env.listPorts()
      const port =
        serial === undefined
          ? ports.find((p) => !before.includes(p.path))
          : ports.find((p) => p.serialNumber === serial)
      return port?.path
    },
    PORT_TIMEOUT_MS,
    env.clock,
  )
}
