import {randomBytes} from 'node:crypto'
import {
  chmodSync,
  closeSync,
  mkdirSync,
  openSync,
  readFileSync,
  renameSync,
  statSync,
  unlinkSync,
  writeFileSync,
} from 'node:fs'
import {dirname, join} from 'node:path'

import {paths} from './envPaths.ts'

/**
 * Stores the host secret and each provisioned device's generation counter in
 * `matter.json` (mode 0600) in the user's config folder, outside any project.
 */

export interface MatterSecrets {
  secret: Uint8Array
  /** Device id → generation counter of the device's pairing code. */
  devices: Record<string, number>
}

/** Format of matter.json. A newer CLI that changes the format bumps it, and
 *  this one refuses that file rather than drop what it does not know. */
const MATTER_SECRETS_VERSION = 1

/** matter.json was written by a mikro with a newer format. */
export class MatterSecretsVersionError extends Error {}

export function matterSecretsPath(): string {
  return join(paths.config, 'matter.json')
}

/** Returns undefined when no file exists. Throws if the file cannot be read or parsed. */
export function readMatterSecrets(file = matterSecretsPath()): MatterSecrets | undefined {
  let raw: string
  try {
    raw = readFileSync(file, 'utf-8')
  } catch (err) {
    if ((err as NodeJS.ErrnoException).code === 'ENOENT') return undefined
    throw err
  }
  const json: unknown = JSON.parse(raw)
  if (typeof json !== 'object' || json === null) throw new Error(`${file} holds no valid secret`)
  const parsed = json as {version?: unknown; secret?: unknown; devices?: unknown}
  if (parsed.version !== MATTER_SECRETS_VERSION) {
    if (typeof parsed.version !== 'number') throw new Error(`${file} has no format version`)
    throw new MatterSecretsVersionError(
      `${file} has format version ${parsed.version}, which this version of mikro cannot read`,
    )
  }
  const secret =
    typeof parsed.secret === 'string' ? Buffer.from(parsed.secret, 'base64') : undefined
  if (secret?.length !== 32) throw new Error(`${file} holds no valid secret`)
  const devices: Record<string, number> = {}
  if (parsed.devices && typeof parsed.devices === 'object') {
    for (const [id, generation] of Object.entries(parsed.devices)) {
      if (Number.isInteger(generation) && (generation as number) >= 0) {
        devices[id] = generation as number
      }
    }
  }
  return {secret: new Uint8Array(secret), devices}
}

export function newMatterSecrets(): MatterSecrets {
  return {secret: new Uint8Array(randomBytes(32)), devices: {}}
}

export function writeMatterSecrets(secrets: MatterSecrets, file = matterSecretsPath()): void {
  mkdirSync(dirname(file), {recursive: true, mode: 0o700})
  const content = JSON.stringify(
    {
      version: MATTER_SECRETS_VERSION,
      secret: Buffer.from(secrets.secret).toString('base64'),
      devices: secrets.devices,
    },
    null,
    2,
  )
  // Written whole and renamed, so a crash never leaves half a secret.
  const tmp = `${file}.${process.pid}.tmp`
  writeFileSync(tmp, `${content}\n`, {mode: 0o600})
  chmodSync(tmp, 0o600)
  renameSync(tmp, file)
}

const LOCK_WAIT_MS = 10_000
/** An empty lock this old was left by a process that died before writing its PID. */
const EMPTY_LOCK_STALE_MS = 5_000

function isRunning(pid: number): boolean {
  try {
    process.kill(pid, 0)
    return true
  } catch (err) {
    return (err as NodeJS.ErrnoException).code === 'EPERM'
  }
}

function ignoreMissing(action: () => void): void {
  try {
    action()
  } catch (err) {
    if ((err as NodeJS.ErrnoException).code !== 'ENOENT') throw err
  }
}

/** Whether the lock holding `content` was left by a process that died. */
function isStale(lockFile: string, content: string): boolean {
  if (content === '') return Date.now() - statSync(lockFile).mtimeMs > EMPTY_LOCK_STALE_MS
  const holder = Number(content)
  return Number.isInteger(holder) && holder > 0 && !isRunning(holder)
}

/** Removes a stale lock. Renamed away first, so of two processes taking over the
 *  same lock only one removes it, and one that got a fresh lock puts it back. */
function takeOver(lockFile: string, content: string): void {
  const moved = `${lockFile}.${process.pid}.stale`
  ignoreMissing(() => {
    renameSync(lockFile, moved)
    if (readFileSync(moved, 'utf-8') === content) unlinkSync(moved)
    else renameSync(moved, lockFile)
  })
}

/** Takes the lock beside `file`, or throws after waiting LOCK_WAIT_MS. */
async function lock(file: string): Promise<() => void> {
  const lockFile = `${file}.lock`
  mkdirSync(dirname(file), {recursive: true, mode: 0o700})
  const deadline = Date.now() + LOCK_WAIT_MS
  for (;;) {
    try {
      const fd = openSync(lockFile, 'wx', 0o600)
      writeFileSync(fd, String(process.pid))
      closeSync(fd)
      return () => ignoreMissing(() => unlinkSync(lockFile))
    } catch (err) {
      if ((err as NodeJS.ErrnoException).code !== 'EEXIST') throw err
    }
    let content: string
    let stale: boolean
    try {
      content = readFileSync(lockFile, 'utf-8')
      stale = isStale(lockFile, content)
    } catch (err) {
      if ((err as NodeJS.ErrnoException).code === 'ENOENT') continue
      throw err
    }
    if (stale) {
      takeOver(lockFile, content)
      continue
    }
    if (Date.now() > deadline) {
      throw new Error(
        `${lockFile} is held by another mikro process (PID ${content || 'unknown'}); wait for that process to finish and try again`,
      )
    }
    await new Promise((resolve) => setTimeout(resolve, 50))
  }
}

/**
 * Reads, changes and writes the file under a lock, so runs in parallel neither
 * create two secrets nor drop each other's devices. Returns what was written.
 */
export async function updateMatterSecrets(
  change: (current: MatterSecrets | undefined) => MatterSecrets,
  file = matterSecretsPath(),
): Promise<MatterSecrets> {
  const unlock = await lock(file)
  try {
    const next = change(readMatterSecrets(file))
    writeMatterSecrets(next, file)
    return next
  } finally {
    unlock()
  }
}
