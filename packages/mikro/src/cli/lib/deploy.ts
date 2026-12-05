import * as pathlib from 'node:path'

import {access, readdir, readFile, stat} from 'fs/promises'
import {SerialPort} from 'serialport'

import {formatDeviceList} from './deviceLabel.ts'
import {matchPortToken} from './deviceName.ts'
import {parseDotenv} from './dotenv.ts'
import {UserError} from './errorMessage.ts'
import {TOKEN_ENV} from './registryConfig.ts'
import {TROUBLESHOOTING_URL} from './troubleshooting.tsx'

export const BAUD_RATE = 115200

export interface PortInfo {
  path: string
  manufacturer?: string
  serialNumber?: string
  vendorId?: string
}

/** The device `resolveDevice` looked for is not connected. `devices` are the ones that are. */
export class DeviceNotFoundError extends UserError {
  readonly devices: readonly PortInfo[]
  constructor(message: string, devices: readonly PortInfo[]) {
    super(message)
    this.devices = devices
  }
}

export async function resolvePort(explicit?: string): Promise<string> {
  return (await resolveDevice(explicit)).path
}

/** Like `resolvePort`, but returns the device, which carries its USB serial number. */
export async function resolveDevice(explicit?: string): Promise<PortInfo> {
  const devices: PortInfo[] = (await SerialPort.list()).filter((p) => p.serialNumber)

  if (explicit) {
    // `explicit` may be a device path, an alias name, or a raw serial number.
    const match = matchPortToken(devices, explicit)
    if (!match) {
      const lines = [`Error: Device not found: ${explicit}`]
      if (devices.length > 0) {
        lines.push('\nConnected devices:')
        lines.push(...formatDeviceList(devices).map((l) => `  ${l}`))
      } else {
        lines.push('No devices found')
      }
      lines.push(`See ${TROUBLESHOOTING_URL} for help.`)
      throw new DeviceNotFoundError(lines.join('\n'), devices)
    }
    return match
  }

  if (devices.length === 0) {
    throw new DeviceNotFoundError(
      `No serial devices found\nSee ${TROUBLESHOOTING_URL} for help.`,
      devices,
    )
  }

  if (devices.length === 1) {
    return devices[0]!
  }

  const lines = ['Multiple devices found. Use --port to select one:\n']
  lines.push(...formatDeviceList(devices).map((l) => `  ${l}`))
  throw new UserError(lines.join('\n'))
}

export async function collectFiles(buildDir: string): Promise<{path: string; data: Buffer}[]> {
  const entries = await readdir(buildDir, {recursive: true})
  const files: {path: string; data: Buffer}[] = []

  for (const entry of entries) {
    const full = pathlib.join(buildDir, entry)
    const s = await stat(full)
    if (s.isFile()) {
      files.push({
        path: '/' + entry,
        data: await readFile(full),
      })
    }
  }

  return files
}

async function fileExists(path: string): Promise<boolean> {
  try {
    await access(path)
    return true
  } catch {
    return false
  }
}

export interface EnvVar {
  key: string
  value: string
  secret: boolean
}

export interface LoadEnvOptions {
  /** Directory to scan for .env files. */
  cwd: string
  /** Mode name used to discover .env.<mode> (e.g. 'development', 'production', 'test'). */
  mode: string
  /** Explicit --env-file FILE path (additive, layered after auto-discovery). */
  envFile?: string
  /** When true, skips auto-discovery of .env / .env.<mode>. Explicit files still load. */
  noAutoEnv?: boolean
}

async function readDotenvFile(path: string): Promise<EnvVar[]> {
  const content = await readFile(path, 'utf-8')
  return parseDotenv(content).map(({key, value, noSecret}) => ({
    key,
    value,
    secret: !noSecret,
  }))
}

/**
 * Load env vars from .env files with precedence (later overrides earlier):
 *   1. <cwd>/.env                  (auto, skipped when noAutoEnv)
 *   2. <cwd>/.env.<mode>           (auto, skipped when noAutoEnv)
 *   3. opts.envFile                (explicit --env-file, error if missing)
 *
 * Auto-discovered files are silently skipped if missing.
 * Returned array is deduped by key with last-wins semantics.
 *
 * Vars are marked secret by default. Add a `# @no-secret` comment line
 * directly above an entry to opt that one var out (visible in `mikro env list`).
 */
/**
 * Names that configure the CLI on this workstation and must never reach a
 * device. Everything else in `.env` is deployed, so a workstation credential
 * left there would be written to NVS on every board — and `MIKRO_OTA_TOKEN` is
 * a fleet-wide publish and enroll credential, so one compromised board would
 * hand over every other. Its name is exactly at the NVS key limit, so nothing
 * else stops it.
 */
const HOST_ONLY_ENV = new Set([TOKEN_ENV])

export async function loadEnvFiles(opts: LoadEnvOptions): Promise<EnvVar[]> {
  const vars: EnvVar[] = []

  if (!opts.noAutoEnv) {
    const base = pathlib.join(opts.cwd, '.env')
    if (await fileExists(base)) {
      vars.push(...(await readDotenvFile(base)))
    }
    const modeFile = pathlib.join(opts.cwd, `.env.${opts.mode}`)
    if (await fileExists(modeFile)) {
      vars.push(...(await readDotenvFile(modeFile)))
    }
  }

  if (opts.envFile) {
    if (!(await fileExists(opts.envFile))) {
      throw new UserError(`Env file not found: ${opts.envFile}`)
    }
    vars.push(...(await readDotenvFile(opts.envFile)))
  }

  // Dedup by key, last wins.
  const merged = new Map<string, EnvVar>()
  for (const v of vars) merged.set(v.key, v)
  for (const key of HOST_ONLY_ENV) merged.delete(key)
  return Array.from(merged.values())
}

/** Maximum length of an env var name persisted to ESP32 NVS. */
export const NVS_KEY_MAX_LENGTH = 15

/**
 * Validate that all env var keys fit within NVS's name length limit.
 * Throws with a single error listing every violation.
 */
export function validateNvsKeys(vars: EnvVar[]): void {
  const tooLong = vars.filter((v) => v.key.length > NVS_KEY_MAX_LENGTH)
  if (tooLong.length === 0) return

  const lines = [
    `Env var name(s) exceed NVS limit of ${NVS_KEY_MAX_LENGTH} characters:`,
    ...tooLong.map((v) => `  ${v.key} (${v.key.length} chars)`),
  ]
  throw new UserError(lines.join('\n'))
}
