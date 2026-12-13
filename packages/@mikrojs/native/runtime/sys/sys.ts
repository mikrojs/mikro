import {PanicError, type Result} from 'mikro/result'
import {err, ok} from 'native:mikro/result'
import {
  app,
  board,
  deviceId,
  deviceName as nativeDeviceName,
  firmware,
  gc,
  getWakeupCause,
  jsMemoryUsage,
  memoryUsage,
  resetReason,
  restart,
  setDeviceName as nativeSetDeviceName,
  setTime,
  storageUsage,
  uptime,
  version,
} from 'native:mikro/sys'

import type {DeviceName} from './types.ts'

// The rest are the native functions; their public signatures are in types.ts.
export {
  app,
  board,
  deviceId,
  restart as exit,
  firmware,
  gc,
  getWakeupCause,
  jsMemoryUsage,
  memoryUsage,
  resetReason,
  restart,
  storageUsage,
  uptime,
  version,
}

export function setSystemTime(millisSinceEpoch: number): void
export function setSystemTime(date: Date): void
export function setSystemTime(dateOrMillisSinceEpoch: Date | number): void
export function setSystemTime(dateOrMillisSinceEpoch: Date | number): void {
  return setTime(
    dateOrMillisSinceEpoch instanceof Date
      ? dateOrMillisSinceEpoch.getTime()
      : dateOrMillisSinceEpoch,
  )
}

/**
 * The device's name and the logical revision that orders renames against a
 * registry. Stored as one `[rev, name]` value — the same shape a check-in
 * carries — so the pair can never be read or written half-updated. Revision 0
 * with no name means never named, and callers fall back to {@link deviceId}.
 */
export function deviceName(): DeviceName {
  const raw = nativeDeviceName()
  if (typeof raw !== 'string') return {rev: 0}
  try {
    const pair = JSON.parse(raw) as unknown
    if (!Array.isArray(pair)) return {rev: 0}
    const rev: unknown = pair[0]
    if (typeof rev !== 'number' || !Number.isInteger(rev) || rev < 0) return {rev: 0}
    const value: unknown = pair[1]
    return typeof value === 'string' && value !== '' ? {rev, name: value} : {rev}
  } catch {
    return {rev: 0}
  }
}

/** Persist a name pair, e.g. one adopted from a registry check-in. */
export function setDeviceName(value: DeviceName): void {
  nativeSetDeviceName(
    JSON.stringify(value.name === undefined ? [value.rev] : [value.rev, value.name]),
  )
}

export function panic(message: string): never {
  throw new PanicError(message)
}

const buildDate = new Date(firmware.date)

export class MonotonicTimestamp {
  readonly uptimeMs: number

  private constructor(uptimeMs: number) {
    this.uptimeMs = uptimeMs
  }

  static now(): MonotonicTimestamp {
    return new MonotonicTimestamp(uptime().rtc)
  }

  /** Rehydrate a previously-serialized timestamp. `uptimeMs` must be a
   *  value that originated from `.uptimeMs` on a MonotonicTimestamp taken
   *  within the current RTC reset cycle; values from prior reset cycles
   *  will resolve to meaningless wall-clock times because the RTC counter
   *  reset between then and now. Callers must guard cross-reset-cycle
   *  misuse themselves (e.g. via a cold-boot session id). */
  static fromRtcMs(uptimeMs: number): MonotonicTimestamp {
    return new MonotonicTimestamp(uptimeMs)
  }

  /** Elapsed ms since another MonotonicTimestamp (NTP-independent) */
  since(other: MonotonicTimestamp): number {
    return this.uptimeMs - other.uptimeMs
  }

  /** Resolve to wall-clock epoch ms */
  private resolveMs(): number {
    const elapsed = uptime().rtc - this.uptimeMs
    return Date.now() - elapsed
  }

  wallDate(): Result<Date, 'ClockNotSynced'> {
    const date = new Date(this.resolveMs())
    if (date < buildDate) return err('ClockNotSynced' as const)
    return ok(date)
  }
}
