import * as readline from 'node:readline/promises'

import type {InferValue} from '@optique/core/parser'
import figures from 'figures'
import {firstValueFrom} from 'rxjs'
import {SerialPort} from 'serialport'

import {BAUD_RATE, resolvePort} from '../lib/deploy.ts'
import {triggerSafeMode} from '../lib/recover.ts'
import {assertCanEraseAll, connectRepl, type ReplSession} from '../lib/session.ts'
import {createSerialTransport, serialOpenError} from '../lib/transport.ts'
import type {args} from './clean.args.ts'

const green = (s: string) => `\x1b[32m${s}\x1b[0m`
const yellow = (s: string) => `\x1b[33m${s}\x1b[0m`
const red = (s: string) => `\x1b[31m${s}\x1b[0m`
const dim = (s: string) => `\x1b[2m${s}\x1b[0m`

export async function run(config: InferValue<typeof args>): Promise<void> {
  const isFull = config.full === true
  const skipConfirm = config.yes === true
  const doRecover = config.recover === true
  await cleanDevice(config.port, isFull, skipConfirm, doRecover)
}

async function cleanDevice(
  portOption: string | undefined,
  full: boolean,
  skipConfirm: boolean,
  recover: boolean,
): Promise<void> {
  if (full && !skipConfirm) {
    const confirmed = await confirm(
      'This will delete all files and environment variables on the device.',
    )
    if (!confirmed) return
  }

  const devicePath = await resolvePort(portOption)
  log(dim(`Connecting to ${devicePath}…`))

  const serial = new SerialPort({path: devicePath, baudRate: BAUD_RATE, autoOpen: false})
  await new Promise<void>((resolve, reject) => {
    serial.open((err) => (err ? reject(serialOpenError(devicePath, err)) : resolve()))
  })
  // IMPORTANT: create the session BEFORE triggerSafeMode so connectRepl's
  // eager subscription is listening when the post-reset MSG_READY arrives.
  // If we reverse the order, the bytes from the device's boot phase reach
  // node-serialport before any listener exists and get dropped on the floor.
  const transport = createSerialTransport(serial)
  const session = connectRepl(transport)
  // A full clean runs in safe mode: a file the app holds open cannot be removed.
  if (recover || full) {
    log(dim('Triggering safe mode…'))
    await triggerSafeMode(serial)
  }

  try {
    if (full) {
      await cleanDeviceFull(session)
    } else {
      await cleanDeviceApp(session)
    }

    log(`${green(figures.tick)} Device restarted`)
  } catch (err) {
    log(`${red(figures.cross)} ${err instanceof Error ? err.message : String(err)}`)
    process.exit(1)
  } finally {
    session.close()
    serial.close()
  }
}

async function cleanDeviceApp(session: ReplSession): Promise<void> {
  // Direct ERASE + DONE (no empty deploy staging, no .checksums stub)
  await session.eraseApp({restart: true})
  log(`${green(figures.tick)} Removed deployed app`)
}

async function cleanDeviceFull(session: ReplSession): Promise<void> {
  assertCanEraseAll(await firstValueFrom(session.awaitReady$()))
  const entries = await session.config.list()
  for (const entry of entries) {
    await session.config.delete(entry.key)
  }
  log(`${green(figures.tick)} Cleared environment variables`)

  await session.eraseAll()
  log(`${green(figures.tick)} Removed all files`)
}

async function confirm(msg: string): Promise<boolean> {
  if (!process.stdin.isTTY) {
    log(red('Error: --full requires confirmation. Use -y to skip in non-interactive mode.'))
    process.exit(1)
  }
  const rl = readline.createInterface({input: process.stdin, output: process.stderr})
  try {
    log(`${yellow(figures.warning)} ${msg}`)
    const answer = await rl.question('Continue? (y/N) ')
    return answer.toLowerCase() === 'y'
  } finally {
    rl.close()
  }
}

// eslint-disable-next-line no-console
const log = (msg: string) => console.error(msg)
