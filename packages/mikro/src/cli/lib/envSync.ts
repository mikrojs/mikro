import type {DeployOptions, EnvDiff, EnvEntry, EnvVar} from './session.ts'

export const MODE_KEY = 'MIKRO_ENV'

/** Maximum length of an env var name persisted to ESP32 NVS. */
export const NVS_KEY_MAX_LENGTH = 15

/**
 * What a deploy does with the variables loaded from `.env` files:
 * - `compare`: report how they differ from the device's
 * - `mirror`: write them and delete the rest (`--env-file`, the simulator)
 */
export type EnvPolicy = 'compare' | 'mirror'

/** The env part of a deploy. `MIKRO_ENV` is written under both policies: the
 *  value from `.env` when it has one, else `mode`. */
export function planEnv(
  loaded: EnvVar[],
  mode: string,
  policy: EnvPolicy,
): Pick<DeployOptions, 'envVars' | 'pruneEnv' | 'compareEnv'> {
  const modeVar = loaded.find((v) => v.key === MODE_KEY) ?? {
    key: MODE_KEY,
    value: mode,
    secret: false,
  }
  const rest = loaded.filter((v) => v.key !== MODE_KEY)
  if (policy === 'mirror') return {envVars: [modeVar, ...rest], pruneEnv: true}
  return {
    envVars: [modeVar],
    // Nothing loaded: variables set on the device are then the normal case.
    ...(rest.length > 0 ? {compareEnv: rest} : {}),
  }
}

/** How `local` differs from what the device lists, in value or secret flag. A
 *  secret is listed without its value: `sameSecret` says whether the device
 *  found it equal, and one it leaves out lands in `unknown`. */
export function diffEnv(
  local: EnvVar[],
  device: EnvEntry[],
  sameSecret: ReadonlyMap<string, boolean> = new Map(),
): EnvDiff {
  const onDevice = new Map(device.map((e) => [e.key, e]))
  const diff: EnvDiff = {missing: [], different: [], unknown: [], extra: []}
  for (const v of local) {
    const entry = onDevice.get(v.key)
    if (entry === undefined) diff.missing.push(v.key)
    else if (entry.secret !== v.secret) diff.different.push(v.key)
    else if (entry.secret && !sameSecret.has(v.key)) diff.unknown.push(v.key)
    else if (entry.secret ? !sameSecret.get(v.key) : entry.value !== v.value) {
      diff.different.push(v.key)
    }
  }
  const localKeys = new Set(local.map((v) => v.key))
  for (const {key} of device) {
    if (key !== MODE_KEY && !localKeys.has(key)) diff.extra.push(key)
  }
  return diff
}

/** The message for how the device differs from `files`, or undefined when it
 *  does not. `fix` says how to make it match. It is a warning unless all there
 *  is to say is that secrets could not be compared. */
export function formatEnvDiff(
  diff: EnvDiff,
  files: readonly string[],
  fix: string,
): {type: 'info' | 'warn'; text: string} | undefined {
  const {missing, different, unknown, extra} = diff
  const deleting = extra.length > 0 ? `, deleting ${extra.join(', ')}` : ''
  const isTooLong = (key: string) => key.length > NVS_KEY_MAX_LENGTH
  const shorten = missing.some(isTooLong) ? 'shorten the long names, then ' : ''
  const hint = `To make it match${deleting}: ${shorten}${fix}`
  const source = files.join(' and ')
  if (missing.length + different.length + extra.length === 0) {
    if (unknown.length === 0) return undefined
    return {
      type: 'info',
      text: `This firmware cannot compare secrets, so these may differ from ${source}: ${unknown.join(', ')}\n${hint}`,
    }
  }
  const rows = [
    ...missing.map(
      (key) =>
        [
          key,
          isTooLong(key)
            ? `name over ${NVS_KEY_MAX_LENGTH} characters, cannot be written`
            : 'not on the device',
        ] as const,
    ),
    ...different.map((key) => [key, 'different value or secret flag'] as const),
    ...unknown.map((key) => [key, 'secret, may differ'] as const),
    ...extra.map((key) => [key, 'only on the device'] as const),
  ]
  const width = Math.max(...rows.map(([key]) => key.length))
  const list = rows.map(([key, what]) => `  ${key.padEnd(width)}  ${what}`).join('\n')
  return {type: 'warn', text: `The device does not match ${source}:\n${list}\n${hint}`}
}
