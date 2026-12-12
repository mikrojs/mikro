import type {BoardsConfig} from '@mikrojs/firmware/boards'
import type {Schema as MikroSchema} from '@mikrojs/native/runtime/schema/types'

export type WifiCountryCode =
  | 'AT'
  | 'AU'
  | 'BE'
  | 'BG'
  | 'BR'
  | 'CA'
  | 'CH'
  | 'CN'
  | 'CY'
  | 'CZ'
  | 'DE'
  | 'DK'
  | 'EE'
  | 'ES'
  | 'FI'
  | 'FR'
  | 'GB'
  | 'GR'
  | 'HK'
  | 'HR'
  | 'HU'
  | 'IE'
  | 'IN'
  | 'IS'
  | 'IT'
  | 'JP'
  | 'KR'
  | 'LI'
  | 'LT'
  | 'LU'
  | 'LV'
  | 'MT'
  | 'MX'
  | 'NL'
  | 'NO'
  | 'NZ'
  | 'PL'
  | 'PT'
  | 'RO'
  | 'SE'
  | 'SI'
  | 'SK'
  | 'TW'
  | 'US'

export interface MikroJSSimConfig {
  /** QuickJS heap memory limit. Number of bytes, or string with K/M suffix (e.g. '300k'). */
  memLimit?: number | string
  /** Virtual filesystem size limit. Number of bytes, or string with K/M suffix (e.g. '1m'). */
  fsLimit?: number | string
  /** Filesystem sandbox root directory. Defaults to .mikro/sim-fs. */
  fsRoot?: string
}

export type Minifier = 'esbuild' | 'terser' | 'swc'
export type MinifyLevel = 'default' | 'max'
export type LogLevel = 'none' | 'error' | 'warn' | 'info' | 'debug'

export interface MikroJSBuildConfig {
  /** Bundle user code into a single module via esbuild, with tree-shaking.
   * Firmware builtins (mikro/*) and native modules stay external. Reduces QuickJS per-module overhead
   * and strips unused code paths, at the cost of less informative stack
   * traces. Default: false (per-file transform). */
  bundle?: boolean
  /** Which minifier to use. Requires the corresponding package to be
   * installed: 'terser' for terser, '@swc/core' for swc. esbuild is
   * always available. Default: 'esbuild'. */
  minifier?: Minifier
  /** Minification level. 'default' uses safe transforms only. 'max' enables
   * unsafe transforms (multiple compress passes, toplevel mangling,
   * pure_getters, unsafe_arrows, unsafe_math, unsafe_methods) for the
   * smallest possible output. Default: 'default'. */
  minifyLevel?: MinifyLevel
  /** Build-time log level. Console methods below this threshold are
   * eliminated as dead code by the minifier (via `pure_funcs`). For
   * helper functions that compute values only used in log calls,
   * annotate with `@__PURE__` so the minifier can cascade the removal:
   *
   * ```ts
   * const m = \/\* @__PURE__ \*\/ memoryUsage()
   * console.log(`[mem] heap: ${m.heapUsed}`)
   * // both statements eliminated at logLevel: 'warn'
   * ```
   *
   * Levels from most to least verbose: 'debug' > 'info' > 'warn' > 'error' > 'none'.
   * CLI `--loglevel` flag overrides this setting. Default: 'info' in the
   * production environment, 'debug' in development and test (see {@link MikroEnv}). */
  logLevel?: LogLevel
  /** Glob patterns, relative to the project root, for files to deploy at their
   * project paths besides the ones the build finds. The build deploys a file
   * the app reads with `readFile` or `readStream` from `mikro/fs` when it can
   * work out the path: a relative string, or `import.meta.dirname` followed by
   * a string. List here the files it reads by a computed path:
   *
   * ```ts
   * build: {include: ['app/static/**']}
   * ```
   */
  include?: string[]
}

export interface MikroJSWifiConfig {
  /** Two-letter ISO 3166-1 country code for the WiFi regulatory domain. */
  country?: WifiCountryCode
  /** DHCP hostname advertised by the STA interface. Defaults to
   * `mikrojs-<device-id>` when unset. RFC 1123: letters, digits, hyphens
   * only; must not start or end with a hyphen; max 63 chars. */
  hostname?: string
}

/** The names a Matter device reports to controllers. Each is at most 32 bytes,
 * without quotes, backslashes or control characters. */
export interface MikroJSMatterConfig {
  /** Default: 'Mikro.js'. */
  vendorName?: string
  /** Default: the board name. */
  productName?: string
}

export type LogFlush = 'line' | 'error'

export interface MikroJSLogFileOptions {
  /** Directory on the device filesystem where the log file lives. The
   * actual file is always `<dir>/log.txt` (rotated as `log.txt.1`).
   * Default: '/appfs/logs'. */
  dir?: string
  /** Maximum file size before rotation. Number of bytes, or string with
   * K/M suffix (e.g. '64k', '1m'). At cap, `log.txt` is renamed to
   * `log.txt.1` (replacing any previous generation) and a fresh
   * `log.txt` is started. Total flash usage is bounded at 2 × maxSize.
   * Default: '64k'. */
  maxSize?: number | string
  /** When to commit buffered writes to flash. 'line' flushes after every
   * newline (strongest post-mortem guarantee, hardest on flash). 'error'
   * buffers in RAM and flushes on warn/error lines or when the buffer
   * fills. Default: 'error'. */
  flush?: LogFlush
}

/** What the device does after an uncaught exception (a "panic").
 *
 * `delay` is the grace window (ms) the device stays awake and reachable
 * before acting. The protocol REPL keeps servicing deploy / clean /
 * --recover commands during it, so a long enough delay lets the host break
 * a tight crash loop; short enough keeps the device converging when no one
 * is watching. Default: `1000`.
 *
 * - `restart` (default): reboot after the grace window.
 * - `deepSleep`: deep-sleep for `duration` ms after the grace window; the
 *   timer wake reboots the chip (the wake IS the restart). Conserves battery
 *   for field devices, at the cost of being unreachable while asleep. Keep
 *   `delay` low (or `0`) in the field; raise it on the bench so you can still
 *   grab the device before it goes dark. */
export type MikroJSPanicAction =
  | {mode: 'restart'; delay?: number}
  | {mode: 'deepSleep'; delay?: number; duration: number}

export interface MikroJSWatchdogConfig {
  /** Max ms one event-loop turn may hold the loop before it is interrupted.
   *  Default 30000. `false` disables. */
  blocking?: number | false
  /** Max ms between `watchdog.feed()` calls before `onPanic` acts. The app
   *  decides what counts as progress; this decides how long without it is
   *  too long. Off by default. */
  feed?: number
  /** Max ms the device may stay awake in one wake cycle before `onPanic`
   *  acts. Unlike `feed`, nothing can extend it. For apps that wake, work,
   *  and deep-sleep; leave unset on a device that stays powered. Off by
   *  default. */
  awake?: number
}

/** A firmware feature a builtin module can be gated behind. Mirrors the
 * `feature` gates declared in @mikrojs/native/runtime/modules.json. */
export type FirmwareFeature = 'wifi' | 'ble' | 'i2s' | 'matter'

export interface MikroJSConfig {
  /** The board this project targets (e.g. 'esp32c6-generic'). `mikro flash`
   * uses it when no `--board` flag is given, and so does the reflash that
   * `mikro deploy --yes` runs over incompatible firmware. */
  board?: string
  /** Firmware features the app needs even when no static import shows it
   * (e.g. an app that only ever import()s mikro/ble). A deploy to firmware
   * without one of them is refused, the same as for a statically imported
   * module. Only a direct `import('mikro/ble')` leaves ble optional: a file
   * of your own that is loaded with import() and imports mikro/ble
   * statically makes ble required. */
  features?: FirmwareFeature[]
  /** Behavior after an uncaught exception. Default:
   * `{mode: 'restart', delay: 1000}`. */
  onPanic?: MikroJSPanicAction
  /** Watchdog limits. All three route through `onPanic` when they fire.
   * See the `watchdog` section of the config docs. */
  watchdog?: MikroJSWatchdogConfig
  /** The app's OTA config schema, built with `mikro/schema`. Serialized into
   * `mikro.app.json` at `mikro ota pack` and sent to the registry at push, so
   * a registry can render a config form and validate what it serves. Import
   * it from app source (`import {ConfigSchema} from './src/config.ts'`) so
   * the app's `ota.config()` reads are typed by the same definition; the
   * schema itself never enters the app bundle. Must be an `object()` without
   * `unknown()` or `optional()` around objects/arrays. */
  otaConfigSchema?: MikroSchema
  stackSize?: number
  memReserved?: number
  /** Maximum size in bytes for a single `readFile()` call. Larger files
   * return an `FSError` with `name: 'TooLarge'`. Use `readStream()` to
   * stream larger files. Accepts a number of bytes, or a string with a
   * `K`, `M`, or `G` suffix (e.g. `'128k'`, `'1m'`). Default: 65536 (64 KiB). */
  fsReadMax?: number | string
  wifi?: MikroJSWifiConfig
  /** Used by firmware that has `mikro/matter`. */
  matter?: MikroJSMatterConfig
  /** File logging to the device filesystem. Captures console output and
   * native log calls into a rotated log file for post-mortem debugging.
   * Use `true` for defaults, or an options object to override individual
   * settings. Omit to disable. */
  logFile?: true | MikroJSLogFileOptions
  /** Simulator-only options. Stripped from the bundled config before deploy. */
  sim?: MikroJSSimConfig
  /** Build-time options. Stripped from the bundled config before deploy. */
  build?: MikroJSBuildConfig
  /** Per-environment overrides. Each entry is shallow-merged over the base
   * config (the surrounding fields) for that environment. The `env` map is
   * removed from the config deployed to the device. See {@link MikroEnv} for
   * how each environment maps to commands.
   *
   * The merge is shallow: each field in an override replaces the base value
   * wholesale (no field-by-field merging, so an override can't leave stray
   * fields behind). To keep some of a base group like `build`, spread it.
   * Every environment merges over the base independently; an omitted
   * environment is just the base.
   *
   * ```ts
   * export default defineConfig({
   *   build: {minifyLevel: 'max'},
   *   env: {
   *     // Write logs to flash and deep-sleep after a crash.
   *     production: {logFile: true, onPanic: {mode: 'deepSleep', delay: 0, duration: 600000}},
   *     // Keep all logs; wait before restarting after a crash.
   *     development: {build: {logLevel: 'debug'}, onPanic: {mode: 'restart', delay: 5000}},
   *   },
   * })
   * ``` */
  env?: Partial<Record<MikroEnv, MikroJSConfigOverride>>
}

/** The environment a build runs in:
 * - `production` — `mikro deploy`, `mikro build`
 * - `development` — `mikro dev`, `mikro sim deploy`/`dev`/`profile`
 * - `test` — `mikro test`, `mikro sim test`
 *
 * This is the config environment only — the granular `.env.<mode>` file a
 * command loads (e.g. `.env.simulator`, `.env.test`) is a separate concern. */
export type MikroEnv = 'development' | 'production' | 'test'

/** Fields that may be overridden per environment: every {@link MikroJSConfig}
 * field except `env` itself (overrides don't nest). */
export type MikroJSConfigOverride = Omit<MikroJSConfig, 'env'>

export function defineConfig<T extends MikroJSConfig>(config: T) {
  return config
}

export type {BoardConfig, BoardsConfig, Chip} from '@mikrojs/firmware/boards'

/** A board package's boards.config.ts: the boards `mikro fw build` builds,
 *  keyed by the export that declares each (`.` or `./<board>`).
 *
 * ```ts
 * export default defineBoards({
 *   boards: {
 *     './t-display': {chip: 'esp32', nativeModules: ['@acme/drivers/st7789']},
 *   },
 * })
 * ``` */
export function defineBoards<const T extends BoardsConfig>(config: T): T {
  return config
}
