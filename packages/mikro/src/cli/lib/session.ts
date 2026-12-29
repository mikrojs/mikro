/**
 * ReplSession — transport-agnostic protocol session.
 *
 * Usage:
 *   const session = connectRepl(transport)
 *   session.messages$.subscribe(event => ...)
 *   session.eval('1+1')
 *   await session.deploy(files, envVars)
 *   session.close()
 */

import {createHash} from 'node:crypto'
import {readFile} from 'node:fs/promises'

import {decode as decodeCbor} from 'cbor2'
import {
  catchError,
  concat,
  defer,
  endWith,
  filter,
  finalize,
  first,
  firstValueFrom,
  from,
  ignoreElements,
  map,
  merge,
  mergeMap,
  type MonoTypeOperatorFunction,
  type Observable,
  of,
  scan,
  share,
  shareReplay,
  Subject,
  type Subscription,
  switchMap,
  takeUntil,
  tap,
  timeout,
  timer,
} from 'rxjs'

import {customFirmwareOf, genericBoardOf} from './bundledFirmware.ts'
import {DEVICE_BUILD_UPLOAD} from './deviceDirs.ts'
import {decodeDeviceName} from './deviceName.ts'
import {diffEnv} from './envSync.ts'
import {describeError, UserError} from './errorMessage.ts'
import {
  checkFirmwareCompat,
  type FirmwareCompatDirection,
  FirmwareIncompatibleError,
  formatAdvisory,
  formatBestEffortWarning,
  formatCustomIncompatibleError,
  formatIncompatibleError,
} from './firmwareCompat.ts'
import {detectPreferredPm} from './pkgManager.ts'
import {
  buildCompleteCommand,
  buildConfigCompareCommand,
  buildConfigDeleteCommand,
  buildConfigListCommand,
  buildConfigSetCommand,
  buildDeployAbortCommand,
  buildDeployBuildCommand,
  buildDeployChecksumListCommand,
  buildDeployDoneCommand,
  buildDeployEraseAllCommand,
  buildDeployEraseCommand,
  buildDeployKeepManyCommand,
  buildDeployPutChunkCommand,
  buildDeployPutCommand,
  buildDeployResultCommand,
  buildDirectiveCommand,
  buildEvalCommand,
  buildExitCommand,
  buildFsGetCommand,
  buildHelloCommand,
  buildKvDeleteCommand,
  buildKvSetCommand,
  buildLogResetCommand,
  buildMatterDecommissionCommand,
  buildRestartCommand,
  buildRuntimePauseCommand,
  buildRuntimeResumeCommand,
  type CompletionResult,
  type DeviceChecksums,
  type Frame,
  FrameParser,
  frameToMessage,
  type KvNamespace,
  parseChecksumListPayload,
  parseCompletions,
  parseDeployResultPayload,
} from './protocol.ts'
import type {Transport} from './transport.ts'
import {TROUBLESHOOTING_URL} from './troubleshooting.tsx'

// ── Event types ────────────────────────────────────────────────────

export interface FirmwareAdvisory {
  /** 'incompatible' is only set in best-effort mode, where an out-of-range
   *  firmware is downgraded from a hard error to a warning. */
  kind: FirmwareCompatDirection | 'incompatible'
  message: string
}

export interface ReadyEvent {
  type: 'ready'
  chip: string | null
  id: string | null
  version: string | null
  /** Firmware identity: the package name of the firmware project the device
   *  was built from. Absent on firmware predating identity reporting, which
   *  callers treat as the stock build. */
  fw?: string | undefined
  /** The device's own name, when one is set (mik.sys `name`). Absent means
   *  none is set and callers derive one from the device id. */
  name?: string | undefined
  /** Logical revision of `name`, bumped by every deliberate rename on either
   *  side. Absent (firmware predating name sync) is treated as 0. */
  nameRev?: number | undefined
  /** The stored name pair could not be read, so `nameRev` is unknown rather
   *  than 0. Callers that write identity must decline instead of assuming. */
  nameCorrupt?: boolean | undefined
  /** JS heap left before `mem_limit` throws, captured before the app was
   *  evaluated. Absent on firmware predating the field. */
  heapFree?: number | undefined
  /** Free system heap at the same moment. Absent on older firmware. */
  systemFree?: number | undefined
  /** The `memReserved` the device booted with, which set `mem_limit`. Lets the
   *  host spot a device still running a config older than the project's. */
  memReserved?: number | undefined
  /** Board the firmware was built for (e.g. 'esp32c6-generic'). Absent on
   *  firmware predating board reporting. */
  board?: string | undefined
  /** Firmware features compiled in (e.g. ['wifi', 'i2s']). Absent on legacy
   *  firmware, which callers treat as unknown: no feature gating. */
  features?: string[] | undefined
  /** Package native modules compiled in (e.g. ['@mikrojs/drivers/sh8601']; empty
   *  on a generic build). Absent on firmware predating the field, which
   *  callers treat as unknown — no native module gating. */
  natives?: string[] | undefined
  /** Revision of the command set the firmware answers (`proto` in MSG_READY).
   *  Absent on firmware predating it, which callers treat as 0. */
  protocolRev?: number | undefined
  advisory?: FirmwareAdvisory | null
}

export interface TextEvent {
  type: 'log' | 'warn' | 'error' | 'info' | 'debug' | 'result' | 'eval_error'
  text: string
  /** Attached by the REPL state machine to `result`/`eval_error` entries so the
   *  eval duration (from the preceding `prompt`) renders on the result line. */
  timing?: string
}

export interface CompletionsEvent {
  type: 'completions'
  result: CompletionResult
}

export interface PromptEvent {
  type: 'prompt'
  timing: string
}

export interface RawEvent {
  type: 'raw'
  text: string
}

export interface OkEvent {
  type: 'ok'
  payload: Buffer
}

export interface ErrEvent {
  type: 'err'
  message: string
}

export interface ChecksumResultEvent {
  type: 'checksum_result'
  match: boolean
  /** File entries in the device's manifest. Undefined on firmware that does not report it. */
  fileCount?: number
}

export interface ConfigEntriesEvent {
  type: 'config_entries'
  entries: EnvEntry[]
}

export interface FsChunkEvent {
  type: 'fs_chunk'
  data: Buffer
}

export interface TestEvent {
  type: 'test'
  data: Record<string, unknown>
}

export interface ManifestDoneEvent {
  type: 'manifest_done'
}

export interface DisconnectEvent {
  type: 'disconnect'
  error?: string
}

/** Emitted by `createSupervisedSession` when the underlying serial transport
 *  drops but a reconnect attempt is in progress. The state machine renders
 *  a subtle "reconnecting…" line. */
export interface ReconnectingEvent {
  type: 'reconnecting'
}

/** Emitted by `createSupervisedSession` after the reconnect handshake
 *  succeeds (a fresh MSG_READY arrives via the new transport). The state
 *  machine's `ready` reducer already handles the transition back to
 *  `ready`; this event is informational. */
export interface ReconnectedEvent {
  type: 'reconnected'
}

export type ReplEvent =
  | ReadyEvent
  | TextEvent
  | CompletionsEvent
  | PromptEvent
  | RawEvent
  | OkEvent
  | ErrEvent
  | ChecksumResultEvent
  | ConfigEntriesEvent
  | FsChunkEvent
  | TestEvent
  | ManifestDoneEvent
  | DisconnectEvent
  | ReconnectingEvent
  | ReconnectedEvent

/** Response events that deploy/config commands wait for */
type ResponseEvent = OkEvent | ErrEvent | ChecksumResultEvent | ConfigEntriesEvent

/** True for a device error that carries strerror(ENOSPC). */
function isStorageFull(err: unknown): boolean {
  return err instanceof UserError && err.message.includes('No space left on device')
}

/** Errors the stream with a UserError when the device disconnects, so a wait
 * for some later event ends there. `context` names what was waiting. */
export function failOnDisconnect(context: string): MonoTypeOperatorFunction<ReplEvent> {
  return tap((event) => {
    if (event.type === 'disconnect') {
      throw new UserError(`The device disconnected during ${context}`, {cause: event.error})
    }
  })
}

function isResponseEvent(event: ReplEvent): event is ResponseEvent {
  return (
    event.type === 'ok' ||
    event.type === 'err' ||
    event.type === 'checksum_result' ||
    event.type === 'config_entries'
  )
}

// ── Deploy types ───────────────────────────────────────────────────

export interface DeployFile {
  path: string
  data: Buffer
}

export interface EnvVar {
  key: string
  value: string
  secret: boolean
}

/** Names of the variables that differ between `.env` files and the device. */
export interface EnvDiff {
  missing: string[]
  /** In value or secret flag. */
  different: string[]
  /** Secrets on the device, whose values it does not send. */
  unknown: string[]
  /** Only on the device. */
  extra: string[]
}
export interface EnvOptions {
  /** Variables to write. The device's other variables stay. */
  envVars?: EnvVar[]
  /** Delete the variables that are not in `envVars`. */
  pruneEnv?: boolean
  /** Report how these differ from the device's variables, in an `env_diff`
   *  event. The ones in `envVars` are written, so they are left out. */
  compareEnv?: EnvVar[]
}

export interface DeployOptions extends EnvOptions {
  files: DeployFile[]
  force?: boolean
  erase?: boolean
  restart?: boolean
  /** When true, restart the device even if the deploy short-circuits as a
   * no-op (no file changes, no env changes). `mikro test` needs this so a
   * re-run against an unchanged app still boots fresh and the supervisor
   * picks up the test manifest from a clean runtime. Has no effect when
   * `restart` is false. */
  alwaysRestart?: boolean
  /** Timeout in ms for waiting for device to be ready (default: 10000) */
  timeout?: number
}

export type DeployEvent =
  | {type: 'connecting'}
  | {type: 'checking'; file: string; index: number; total: number}
  | {type: 'uploading'; file: string; index: number; total: number}
  /** Build-deploy only: the packed .tgz is streaming to the device. */
  | {type: 'uploading_build'}
  | {type: 'env_changed'; changed: string[]; removed: string[]}
  /** Only with `compareEnv`. */
  | {type: 'env_diff'; diff: EnvDiff}
  | {type: 'restarting'}
  /** Build-deploy only: the device is rebooting and installing the staged
   *  build; covers the install boot plus the restart into the new app. */
  | {type: 'installing'}
  | {type: 'complete'; deployed: boolean; stats: {put: number; kept: number}}

// ── Config types ───────────────────────────────────────────────────

export interface EnvEntry {
  key: string
  value: string
  secret: boolean
}

// ── Session interface ──────────────────────────────────────────────

export interface ReplSession {
  /** Observable stream of protocol events */
  messages$: Observable<ReplEvent>

  /** Send an eval command */
  eval(code: string): void
  /** Send a directive command */
  directive(name: string): void
  /** Send a tab-completion request */
  complete(partial: string): void
  /** Send exit command */
  exit(): void

  /** Emits each time the device sends MSG_READY (its boot announcement, or
   *  a reply to CMD_HELLO). shareReplay(1) means late subscribers get the
   *  most recent ready event. A host that connected after the device booted
   *  missed the announcement, so something must drive the handshake
   *  (deploy/config/eraseApp do this internally; otherwise call
   *  awaitReady$). */
  ready$: Observable<ReadyEvent>

  /** Send CMD_HELLO repeatedly until the device responds with a fresh
   *  MSG_READY (newer than any pre-restart cached ready). Throws on timeout
   *  or version incompatibility. Most callers can rely on deploy/config
   *  awaiting ready internally; this is for explicit handshake control.
   *
   *  `{fresh: true}` also rejects a ready already delivered in this session,
   *  so the result reflects the device's state now rather than at connect.
   *  Needed when reading a value the running app can change underneath you. */
  awaitReady$(timeoutMs?: number, opts?: {fresh?: boolean}): Observable<ReadyEvent>

  /** High-level incremental deploy. Emits progress events, completes after final event. */
  deploy(options: DeployOptions): Observable<DeployEvent>

  /** Deploy a packed `.tgz` build through the OTA install path. Streams the
   *  build, stages it for install at the next boot (verified now, installed
   *  on a clean heap by the boot reconcile), then restarts and reads the
   *  install outcome back. Errors with `install failed: <reason> (<detail>)`
   *  when the boot install fails; the previous app keeps running. With
   *  `restart: false` the build stays staged and installs at whatever the
   *  next boot is. `timeout` bounds the initial connect handshake only; the
   *  post-restart install window is fixed. Used by `mikro deploy`; `mikro
   *  dev` keeps the per-file {@link deploy} path. Emits the same DeployEvent
   *  progress contract, with `uploading_build` and `installing` in place of
   *  the per-file events. */
  deployBuild(
    tgzPath: string,
    checksum: string,
    options?: EnvOptions & {restart?: boolean; timeout?: number},
  ): Observable<DeployEvent>

  /** Erase the deployed app on the device without re-deploying anything.
   * Sends ERASE + DONE + optional RESTART. Unlike deploy({files: [], erase: true}),
   * this leaves nothing behind: no staged dir, no .checksums stamp, no app at all. */
  eraseApp(options?: {restart?: boolean}): Promise<void>

  /** Remove every file on the device, the app included, then restart it. Check
   *  assertCanEraseAll first: older firmware has no such command. */
  eraseAll(): Promise<void>

  /** Config operations */
  config: {
    list(): Promise<EnvEntry[]>
    set(key: string, value: string, secret: boolean): Promise<void>
    delete(key: string): Promise<void>
  }

  /** KV provisioning: write/delete a kv string value on the device.
   * `namespace: 'sys'` targets `mik.sys` (runtime/provisioning state, e.g.
   * the registry device update key), which deploys never sync or clear;
   * `'kv'` targets the app data store. */
  kv: {
    set(key: string, value: string, namespace: KvNamespace): Promise<void>
    delete(key: string, namespace: KvNamespace): Promise<void>
  }

  /** Pull a file off the device. Streams chunks over the wire and resolves
   * with the concatenated body. Rejects with the device error message
   * (e.g. "open failed: ENOENT") when the path can't be read. */
  fsGet(path: string): Promise<Buffer>

  /** Clear the on-device log files. The device deletes log.txt + log.txt.1
   * and reopens a fresh log without restarting. Resolves once acknowledged. */
  logsReset(): Promise<void>

  /** Runs matter.decommission() on the device; resolves 'not-started' if Matter is not running.
   *  Rejects with DeviceTimeoutError on firmware that does not implement the command. */
  matterDecommission(): Promise<'done' | 'not-started'>

  /** Send restart command */
  restart(): void

  /** Tear down the session */
  close(): void
}

// ── Checksums manifest ─────────────────────────────────────────────

/** Deploy names are relative to the device's app dir. */
const CHECKSUMS_PATH = '/.checksums'

/** Throws when the device's firmware has no erase-all command. */
export function assertCanEraseAll(ready: ReadyEvent): void {
  if ((ready.protocolRev ?? 0) < 2) {
    throw new UserError(
      'This firmware cannot remove all files. Flash newer firmware, or erase the whole flash with mikro erase.',
    )
  }
}

/** Throws when the device's firmware keeps apps the way firmware before 0.24 did. */
function assertCanDeploy(protocolRev: number): void {
  if (protocolRev < 2) {
    throw new UserError(
      'This firmware stores apps differently and cannot take this deploy. Flash newer firmware with mikro flash.',
    )
  }
}

function buildChecksumsManifest(hashes: Map<string, Buffer>): Buffer {
  const lines: string[] = []
  for (const [name, hash] of hashes) {
    lines.push(`${hash.toString('hex')}  ${name}\n`)
  }
  return Buffer.from(lines.join(''))
}

// ── connectRepl ────────────────────────────────────────────────────

/** Window for MSG_READY after CMD_RESTART. A healthy reboot is <1s, but
 * CMD_RESTART itself only gets serviced when the device's JS thread
 * yields — and apps doing display/modem work can block it for several
 * seconds. 10s accommodates both without hanging forever on a wedged
 * device. Callers can override via `DeployOptions.timeout`. */
const READY_TIMEOUT_MS = 10_000
const RESPONSE_TIMEOUT_MS = 30_000
/** Window for MSG_READY after a build deploy's restart. The install boot
 * emits no READY at all (the reconcile runs before the REPL starts), so this
 * one wait spans reboot + gunzip/untar of the whole build to flash + the
 * restart into the installed app. Flash writes on littlefs can be slow for
 * large builds, hence the wide margin over READY_TIMEOUT_MS. */
const INSTALL_READY_TIMEOUT_MS = 60_000
/** How often awaitReady$ re-sends CMD_HELLO while waiting for MSG_READY.
 * The device replies immediately, so a single HELLO normally suffices.
 * Polling exists to cover (a) the post-restart window where the transport
 * is down or the device is mid-reboot and (b) connections established
 * before the device's protocol mode is up. */
const HELLO_POLL_INTERVAL_MS = 250
/** Timeout for protocol commands whose on-device work is near-instant
 * (pause, resume) but whose handler is interleaved with JS. The budget
 * isn't for the command itself — it's for the longest plausible blocking
 * JS turn that delays the next handler tick: the device reads the next
 * command only between event-loop passes, so a TLS handshake, a WiFi
 * connect, or a test file's top-level evaluation all push the ack out. */
const JS_YIELD_TIMEOUT_MS = 30_000
/** Body bytes per CMD_DEPLOY_PUT_CHUNK frame. Sized so a single TLV frame
 * (5-byte header + body) stays well below the device's USJ RX ring with
 * room for the next command's header to land alongside it. Larger chunks
 * trade per-chunk round-trip cost against the risk of overrun on devices
 * with smaller rings — 2 KB is the sweet spot for both the ESP32 USJ peripheral
 * (RX 4 KB) and any plausible UART path. */
const PUT_CHUNK_SIZE = 2048

/** Split file names into KEEP_MANY payloads of at most PUT_CHUNK_SIZE bytes,
 *  the frame size that stays inside the device's RX ring. */
function keepBatches(paths: string[]): string[][] {
  const batches: string[][] = []
  let batch: string[] = []
  let bytes = 0
  for (const path of paths) {
    const size = 2 + Buffer.byteLength(path, 'utf-8')
    if (batch.length > 0 && bytes + size > PUT_CHUNK_SIZE) {
      batches.push(batch)
      batch = []
      bytes = 0
    }
    batch.push(path)
    bytes += size
  }
  if (batch.length > 0) batches.push(batch)
  return batches
}

function formatDuration(ms: number): string {
  return ms >= 1000 ? `${ms / 1000}s` : `${ms}ms`
}

/** Thrown when a protocol command (or the initial handshake) doesn't get
 * a response in time. Carries the timed-out operation label so logs and
 * `--agent` consumers can tell *which* step stalled, while the UI footer
 * can render just the human summary. Callers downstream (devSession,
 * RenderAndExit handlers) classify connection-class failures via
 * `instanceof DeviceTimeoutError` rather than string-matching the
 * message. */
export class DeviceTimeoutError extends UserError {
  readonly name = 'DeviceTimeoutError'
  readonly timeoutMs: number
  readonly context: string | undefined

  constructor(timeoutMs: number, context?: string) {
    const summary = `Device did not respond within ${formatDuration(timeoutMs)}. See ${TROUBLESHOOTING_URL} for help.`
    super(context ? `${summary} (during ${context})` : summary)
    this.timeoutMs = timeoutMs
    this.context = context
  }
}

export interface ConnectReplOptions {
  /**
   * Firmware-version policy for the handshake:
   *   - 'enforce' (default): an incompatible firmware version throws
   *     FirmwareIncompatibleError, blocking the command.
   *   - 'best-effort': an incompatible version is downgraded to a one-time
   *     stderr warning and the command proceeds anyway. For read-only
   *     diagnostic commands (logs, env list) where reading a mismatched
   *     device's state is worth attempting even if the wire protocol may
   *     have drifted.
   *   - 'report': never throws, never prints — just attaches the advisory
   *     (including 'incompatible') to the ReadyEvent. For callers that probe
   *     compatibility and render their own UI (FirmwareGate).
   */
  compat?: 'enforce' | 'best-effort' | 'report'
}

export function connectRepl(
  transport: Transport,
  connectOptions: ConnectReplOptions = {},
): ReplSession {
  const compatPolicy = connectOptions.compat ?? 'enforce'
  const frameParser = new FrameParser()
  let sub: Subscription | undefined
  // Fires once when session.close() runs; lets per-call pipelines (notably
  // awaitReady$'s 10s timeout) terminate cleanly instead of throwing an
  // uncaught DeviceTimeoutError after the caller has been torn down.
  const closed$ = new Subject<void>()

  // Buffer for raw (non-protocol) bytes so we only emit complete lines.
  let rawLineBuf = ''

  // Core observable: transport bytes → parsed ReplEvents (shared/hot).
  // Ends with a 'disconnect' event when the transport completes, or one that
  // carries `error` when it errors (a device that dropped off USB).
  const messages$: Observable<ReplEvent> = transport.data
    .pipe(
      mergeMap((chunk) => {
        const {frames, raw} = frameParser.feed(chunk)
        const events: ReplEvent[] = []

        if (raw) {
          rawLineBuf += raw.toString('utf-8')
          // Emit only complete lines; keep the trailing partial for later
          const lastNewline = rawLineBuf.lastIndexOf('\n')
          if (lastNewline !== -1) {
            const complete = rawLineBuf.slice(0, lastNewline).trim()
            rawLineBuf = rawLineBuf.slice(lastNewline + 1)
            if (complete) events.push({type: 'raw', text: complete})
          }
        }

        for (const frame of frames) {
          const event = frameToEvent(frame)
          if (event) events.push(event)
        }

        return events
      }),
      endWith<ReplEvent>({type: 'disconnect'}),
      catchError((err: unknown) => of<ReplEvent>({type: 'disconnect', error: describeError(err)})),
      finalize(() => {
        frameParser.flush()
        rawLineBuf = ''
      }),
    )
    .pipe(share())

  // Keep the pipeline alive (shared observables need at least one subscriber)
  sub = messages$.subscribe()

  // ready$: emits each time the device sends MSG_READY (after boot or restart).
  // Tagged with a sequence number AND arrival timestamp so awaitReady$ can
  // distinguish a genuinely post-restart ready from one that pre-dates the
  // reboot. After `session.restart()`, two failure modes need filtering:
  //   1. The previously-cached MSG_READY replayed by shareReplay (caught by
  //      sequence number — restart() snapshots the current seq).
  //   2. A pre-restart MSG_READY that was already in the OS read buffer or
  //      otherwise in flight when restart() ran, so it arrives shortly
  //      *after* the seq snapshot but is still from the pre-reboot device
  //      state. The sequence check passes for these, but the timestamp
  //      doesn't: a real post-reboot MSG_READY arrives at least one boot
  //      cycle (~500 ms) later. We require a 1 s blackout to be safe.
  // Both conditions together prevent deploy from sending CMD_RUNTIME_PAUSE
  // while the device is still rebooting (which lands during the USB-CDC
  // re-enumeration window and gets dropped).
  let readySeq = 0
  let lastSeenRestartSeq = -1
  let lastRestartAt = 0
  // Show the firmware "update available" notice at most once per session.
  let advisoryShown = false
  const POST_RESTART_BLACKOUT_MS = 1000
  const readyWithMeta$ = messages$.pipe(
    filter((e): e is ReadyEvent => e.type === 'ready'),
    map((e) => ({event: e, seq: ++readySeq, arrivedAt: Date.now()})),
    shareReplay(1),
  )
  // Eagerly subscribe so shareReplay captures ready events
  sub.add(readyWithMeta$.subscribe())
  const ready$ = readyWithMeta$.pipe(map(({event}) => event))

  /** The error to throw when waiting for a response failed. */
  function responseError(err: unknown, timeoutMs: number, context: string): unknown {
    if (err instanceof Error && err.name === 'TimeoutError') {
      return new DeviceTimeoutError(timeoutMs, context)
    }
    return err
  }

  /** Send a command and wait for the next response event. A timeout is
   * surfaced as a `DeviceTimeoutError` so callers and the UI can tell
   * which operation stalled (the `context` label flows through) and
   * classify it via `instanceof` rather than string-matching. */
  async function sendAndWait(
    frame: Buffer,
    context: string,
    timeoutMs: number = RESPONSE_TIMEOUT_MS,
  ): Promise<ResponseEvent> {
    const response = firstValueFrom(
      messages$.pipe(
        failOnDisconnect(context),
        filter(isResponseEvent),
        first(),
        timeout(timeoutMs),
      ),
    )
    // A failed write rejects below; `response` can reject first (the port's
    // error arrives before the drain callback), with nobody awaiting it yet.
    response.catch(() => {})
    await transport.write(frame)
    try {
      return await response
    } catch (err) {
      throw responseError(err, timeoutMs, context)
    }
  }

  /** Send a command and expect MSG_OK. Throws on MSG_ERR or timeout.
   *  Returns the OK payload so callers can inspect extra bytes (e.g. the
   *  changed/existed flag returned by CONFIG_SET / CONFIG_DELETE). The
   *  `context` label annotates both device-side error responses
   *  (MSG_ERR / unexpected type) and the `DeviceTimeoutError` raised on
   *  timeout. */
  async function sendExpectOk(frame: Buffer, context: string, timeoutMs?: number): Promise<Buffer> {
    const resp = await sendAndWait(frame, context, timeoutMs)
    if (resp.type === 'err') {
      throw new UserError(`${context}: ${resp.message}`)
    }
    if (resp.type !== 'ok') {
      throw new Error(`${context}: unexpected response type '${resp.type}'`)
    }
    return resp.payload
  }

  /** Stream a file to the device as one CMD_DEPLOY_PUT (begin) followed by
   *  one or more CMD_DEPLOY_PUT_CHUNK frames. Each frame awaits MSG_OK
   *  before the next is sent so the device's RX ring can never overrun
   *  regardless of file size. Empty files are valid: BEGIN with size=0
   *  closes the file immediately and no chunks are sent. */
  async function streamPutFile(path: string, data: Buffer): Promise<void> {
    await sendExpectOk(buildDeployPutCommand(path, data.length), `deploy put '${path}'`)
    for (let offset = 0; offset < data.length; offset += PUT_CHUNK_SIZE) {
      const chunk = data.subarray(offset, offset + PUT_CHUNK_SIZE)
      await sendExpectOk(buildDeployPutChunkCommand(chunk), `deploy put chunk '${path}' @${offset}`)
    }
  }

  /** Every checksum the device holds, or undefined when the device cannot
   *  produce the list (it answers MSG_ERR, for example out of memory), which
   *  leaves the CHECKSUM per file. */
  async function listDeviceChecksums(): Promise<DeviceChecksums | undefined> {
    const resp = await sendAndWait(buildDeployChecksumListCommand(), 'deploy checksum list')
    if (resp.type === 'err') return undefined
    if (resp.type !== 'ok') {
      throw new Error(`deploy checksum list: unexpected response type '${resp.type}'`)
    }
    return parseChecksumListPayload(resp.payload)
  }

  /** Set the `envVars` that differ from the device's listing, and with
   *  `pruneEnv` delete what the listing has and `envVars` does not. A secret is
   *  listed without its value, so it is always sent and the device reports
   *  whether it changed. Returns the keys that changed and
   *  the keys removed, from the device's own changed/existed bits. */
  async function syncEnv(
    {envVars = [], pruneEnv = false, compareEnv}: EnvOptions,
    protocolRev: number,
  ): Promise<{changed: string[]; removed: string[]; diff?: EnvDiff}> {
    const changed: string[] = []
    const removed: string[] = []
    if (envVars.length === 0 && compareEnv === undefined) return {changed, removed}

    const tooLong = envVars.filter((v) => Buffer.byteLength(v.key, 'utf-8') > 15)
    if (tooLong.length > 0) {
      throw new UserError(
        `Env key(s) exceed NVS 15-char limit: ${tooLong.map((v) => v.key).join(', ')}`,
      )
    }

    const deviceEntries = await config.list()
    const onDevice = new Map(deviceEntries.map((e) => [e.key, e]))
    for (const v of envVars) {
      const entry = onDevice.get(v.key)
      if (entry && !entry.secret && !v.secret && entry.value === v.value) continue
      const payload = await sendExpectOk(
        buildConfigSetCommand(v.key, v.value, v.secret),
        `config set '${v.key}'`,
      )
      if (payload.length > 0 && payload[0] === 1) changed.push(v.key)
    }

    const desiredKeys = new Set(envVars.map((v) => v.key))
    for (const entry of pruneEnv ? deviceEntries : []) {
      if (desiredKeys.has(entry.key)) continue
      const payload = await sendExpectOk(
        buildConfigDeleteCommand(entry.key),
        `config delete '${entry.key}'`,
      )
      if (payload.length > 0 && payload[0] === 1) removed.push(entry.key)
    }
    if (compareEnv === undefined) return {changed, removed}
    const notWritten = <T extends {key: string}>(vars: T[]) =>
      vars.filter((v) => !desiredKeys.has(v.key))
    const local = notWritten(compareEnv)
    const sameSecret = new Map<string, boolean>()
    // Older firmware ignores the command, and its secrets stay unknown.
    for (const v of protocolRev >= 5 ? local : []) {
      if (onDevice.get(v.key)?.secret !== true) continue
      const payload = await sendExpectOk(
        buildConfigCompareCommand(v.key, v.value),
        `config compare '${v.key}'`,
      )
      sameSecret.set(v.key, payload[0] === 1)
    }
    return {changed, removed, diff: diffEnv(local, notWritten(deviceEntries), sameSecret)}
  }

  /**
   * Wait for device to be ready. Emits the ReadyEvent, then completes.
   * Errors if the device firmware version is incompatible.
   */
  function awaitReady$(
    timeoutMs = READY_TIMEOUT_MS,
    opts?: {fresh?: boolean},
  ): Observable<ReadyEvent> {
    const checkVersion = async (event: ReadyEvent): Promise<ReadyEvent> => {
      const compat = checkFirmwareCompat(event.version)
      if (compat.status === 'match') {
        return {...event, advisory: null}
      }
      const pm = await detectPreferredPm()
      if (compat.status === 'incompatible') {
        // A device reporting a custom firmware identity gets the rebuild
        // message instead of the advice to flash the bundled firmware, and
        // catch sites that auto-reflash read `customFw` off the error to refuse.
        const customFw = customFirmwareOf(event)
        const incompatible =
          customFw !== undefined
            ? formatCustomIncompatibleError(compat, customFw, pm, event.chip ?? undefined)
            : formatIncompatibleError(compat, pm)
        if (compatPolicy === 'enforce') {
          throw new FirmwareIncompatibleError(
            incompatible,
            customFw,
            event.features,
            genericBoardOf(event),
            {chip: event.chip ?? undefined, fw: event.fw},
          )
        }
        // best-effort: warn once and proceed. report: stay silent (the
        // caller renders its own UI from the attached advisory).
        const message =
          compatPolicy === 'best-effort' ? formatBestEffortWarning(compat, pm) : incompatible
        if (compatPolicy === 'best-effort' && !advisoryShown) {
          advisoryShown = true
          process.stderr.write(message + '\n')
        }
        return {...event, advisory: {kind: 'incompatible', message}}
      }
      // status === 'update_available'
      const message = formatAdvisory(compat, pm)
      // report mode stays silent; the soft notice is for direct CLI runs.
      if (compatPolicy !== 'report' && !advisoryShown) {
        advisoryShown = true
        process.stderr.write(message + '\n')
      }
      return {...event, advisory: {kind: compat.direction!, message}}
    }

    const mapTimeout = (ms: number, context: string) =>
      catchError<ReadyEvent, never>((err) => {
        if (err instanceof Error && err.name === 'TimeoutError') {
          throw new DeviceTimeoutError(ms, context)
        }
        throw err
      })

    // The device announces itself once per boot, which a host connecting
    // later has missed, so poll HELLO at a steady interval until a ready
    // arrives. The first tick fires immediately. Best-effort writes: during the post-restart USB-CDC
    // re-enumeration window the transport may reject — swallow and retry on
    // the next tick.
    const hello$ = timer(0, HELLO_POLL_INTERVAL_MS).pipe(
      tap(() => {
        transport.write(buildHelloCommand()).catch(() => {})
      }),
      ignoreElements(),
    )

    // Wait for a ready event whose sequence number is newer than the one
    // captured at the most recent `session.restart()` call. This skips any
    // cached pre-restart ready that shareReplay would otherwise replay, so
    // we don't proceed to send commands while the device is still in the
    // middle of rebooting.
    // `fresh` additionally rejects the cached ready that has already been seen,
    // which is what a caller re-handshaking mid-session needs: without it,
    // shareReplay answers synchronously with the handshake this session opened
    // on, and the "re-read the device's current state" is a no-op. Snapshotted
    // inside defer so it is taken at subscribe time, and a resubscribe (retry,
    // reconnect) re-snapshots rather than reusing a stale floor.
    const ready$ = defer(() => {
      const minSeq = opts?.fresh === true ? readySeq : -1
      return readyWithMeta$.pipe(
        filter(
          ({seq, arrivedAt}) =>
            seq > lastSeenRestartSeq &&
            seq > minSeq &&
            arrivedAt >= lastRestartAt + POST_RESTART_BLACKOUT_MS,
        ),
        map(({event}) => event),
      )
    })

    return merge(hello$, ready$).pipe(
      first(),
      timeout(timeoutMs),
      mapTimeout(timeoutMs, 'handshake'),
      mergeMap(checkVersion),
      takeUntil(closed$),
    )
  }

  /** Promise version for config operations */
  async function awaitReady(): Promise<void> {
    await firstValueFrom(awaitReady$())
  }

  // ── Deploy ─────────────────────────────────────────────────────

  function deploy(options: DeployOptions): Observable<DeployEvent> {
    const readyTimeoutMs = options.timeout ?? READY_TIMEOUT_MS

    return concat(
      of({type: 'connecting'} satisfies DeployEvent),
      awaitReady$(readyTimeoutMs).pipe(
        switchMap((ready) => from(deployAfterReady(options, ready.protocolRev ?? 0))),
      ),
    )
  }

  async function* deployAfterReady(
    options: DeployOptions,
    protocolRev: number,
  ): AsyncGenerator<DeployEvent> {
    const {
      files,
      force = false,
      erase = false,
      restart: shouldRestart = true,
      alwaysRestart = false,
    } = options

    // Older firmware keeps the build elsewhere and would drop or ignore part of it.
    assertCanDeploy(protocolRev)

    let didRestart = false
    let paused = false
    try {
      // Freeze the device's JS runtime so user code can't interleave log
      // output (raw or MSG_LOG) with deploy traffic during the checksum and
      // upload phases. The device already pauses internally on the first
      // deploy command, but that leaves a brief window before the first
      // command arrives; sending PAUSE explicitly up front closes it.
      // A reboot implicitly resumes; otherwise we send RESUME in the finally
      // block. `didRestart` (not `shouldRestart`) drives that decision because
      // the no-op/abort branch skips the restart even when shouldRestart=true.
      // Inside the try so a PAUSE that times out still reaches that finally.
      await sendExpectOk(buildRuntimePauseCommand(), 'runtime pause', JS_YIELD_TIMEOUT_MS)
      paused = true

      // Compute local hashes
      const localHashes = new Map<string, Buffer>()
      for (const file of files) {
        localHashes.set(file.path, createHash('sha256').update(file.data).digest())
      }

      const filesToPut: DeployFile[] = []
      const filesToKeep: string[] = []
      let deviceFileCount: number | undefined

      // With erase, the checksum-based KEEP optimization is unsafe: erase wipes
      // the live appDir before KEEP operations copy from it, so any file marked
      // KEEP would silently drop out of the deploy. Force all files to PUT.
      if (force || erase) {
        filesToPut.push(...files)
      } else {
        // Checksum-based incremental deploy: one CHECKSUM_LIST round trip. A
        // device that cannot list its checksums gets every file.
        const list = files.length > 0 ? await listDeviceChecksums() : undefined
        if (list) deviceFileCount = list.fileCount
        for (let i = 0; i < files.length; i++) {
          const file = files[i]!
          yield {type: 'checking', file: file.path, index: i, total: files.length}
          const hash = localHashes.get(file.path)!.toString('hex')
          if (list?.hashes.get(file.path) === hash) filesToKeep.push(file.path)
          else filesToPut.push(file)
        }
      }

      const {changed: envChanged, removed: envRemoved, diff} = await syncEnv(options, protocolRev)
      if (diff !== undefined) yield {type: 'env_diff', diff}

      const envActuallyChanged = envChanged.length > 0 || envRemoved.length > 0
      // The device holds files the build no longer has. Staging only what the
      // build names drops them at DONE, so the deploy has to go through.
      const filesRemoved = deviceFileCount !== undefined && deviceFileCount > localHashes.size
      const hasChanges = filesToPut.length > 0 || filesRemoved || envActuallyChanged || erase

      // Nothing changed: abort. Restart anyway when the caller asked for
      // it via alwaysRestart (mikro test wants a fresh runtime per run
      // even when files+env are unchanged, so the supervisor re-picks up
      // the manifest from a clean boot).
      if (!hasChanges) {
        await sendExpectOk(buildDeployAbortCommand(), 'deploy abort')
        if (shouldRestart && alwaysRestart) {
          yield {type: 'restarting'}
          lastSeenRestartSeq = readySeq
          lastRestartAt = Date.now()
          await transport.write(buildRestartCommand())
          didRestart = true
        }
        yield {type: 'complete', deployed: false, stats: {put: 0, kept: filesToKeep.length}}
        return
      }

      if (envActuallyChanged) {
        yield {type: 'env_changed', changed: envChanged, removed: envRemoved}
      }

      try {
        // Erase
        if (erase) {
          await sendExpectOk(buildDeployEraseCommand(), 'deploy erase')
        }

        // KEEP unchanged files: as many names per KEEP_MANY as fit a PUT chunk.
        for (const batch of keepBatches(filesToKeep)) {
          await sendExpectOk(buildDeployKeepManyCommand(batch), 'deploy keep')
        }

        // PUT changed/new files
        for (let i = 0; i < filesToPut.length; i++) {
          const file = filesToPut[i]!
          yield {type: 'uploading', file: file.path, index: i, total: filesToPut.length}
          await streamPutFile(file.path, file.data)
        }

        // PUT checksums manifest — but only if we actually have files to track.
        // Otherwise an empty-files + erase deploy would write a stub .checksums
        // file back into the app dir and defeat the erase.
        if (filesToPut.length > 0 || filesToKeep.length > 0) {
          const manifest = buildChecksumsManifest(localHashes)
          await streamPutFile(CHECKSUMS_PATH, manifest)
        }
      } catch (err) {
        // Drop the staged files and end the device's deploy session: they hold
        // the storage the running app needs, and the ERASE + DONE of a later
        // `mikro clean` would promote them. Best-effort; the staging error is
        // the one worth reporting. A device that stopped answering is not
        // asked again.
        if (!(err instanceof DeviceTimeoutError)) {
          await sendExpectOk(buildDeployAbortCommand(), 'deploy abort').catch(() => {})
        }
        if (!isStorageFull(err)) throw err
        throw new UserError(
          erase
            ? "The device's app storage is full: the app does not fit. " +
                'The device has no app installed now'
            : "The device's app storage is full. An incremental deploy needs room for a second " +
                'copy of the app while it stages the new one. Run `mikro clean`, then deploy again',
          {cause: err},
        )
      }

      // Finalize
      await sendExpectOk(buildDeployDoneCommand(), 'deploy done')

      if (shouldRestart) {
        yield {type: 'restarting'}
        lastSeenRestartSeq = readySeq
        lastRestartAt = Date.now()
        await transport.write(buildRestartCommand())
        didRestart = true
      }

      yield {
        type: 'complete',
        deployed: true,
        stats: {put: filesToPut.length, kept: filesToKeep.length},
      }
    } finally {
      // If we didn't actually restart (no-op abort, thrown error, or
      // shouldRestart=false), the runtime is still paused on the device.
      // Resume it so the user's app keeps running. Best-effort: a dropped
      // transport leaves the session_end hook to resume anyway.
      if (!didRestart) {
        if (paused) {
          try {
            await sendExpectOk(buildRuntimeResumeCommand(), 'runtime resume', JS_YIELD_TIMEOUT_MS)
          } catch {
            // Transport likely gone; session_end on device will resume.
          }
        } else {
          // The PAUSE went unanswered but is still queued on the device: it
          // takes effect whenever the blocking JS turn yields, freezing the
          // app with nobody left to resume it (session_end never fires over
          // USB-Serial/JTAG, which reports no EOF). Queue a RESUME behind it.
          // Not awaited — the device is by definition not answering yet.
          transport.write(buildRuntimeResumeCommand()).catch(() => {})
        }
      }
    }
  }

  // ── Build deploy (OTA install path) ───────────────────────────

  /** Deploy a packed `.tgz` build. Mirrors {@link deploy}'s lifecycle (pause,
   *  env diff, restart/resume) but streams a single build and stages it for
   *  install at the next boot instead of per-file PUT/KEEP. The device
   *  verifies the checksum at stage time; the install itself runs from the
   *  boot reconcile on a clean heap, so it succeeds even when the running app
   *  has fragmented the heap. After the restart this reads the install
   *  outcome back via CMD_DEPLOY_RESULT and throws on failure. Does not touch
   *  {@link deploy}. */
  function deployBuild(
    tgzPath: string,
    checksum: string,
    options: EnvOptions & {restart?: boolean; timeout?: number} = {},
  ): Observable<DeployEvent> {
    const readyTimeoutMs = options.timeout ?? READY_TIMEOUT_MS
    return concat(
      of({type: 'connecting'} satisfies DeployEvent),
      awaitReady$(readyTimeoutMs).pipe(
        switchMap((ready) =>
          from(deployBuildAfterReady(tgzPath, checksum, options, ready.protocolRev ?? 0)),
        ),
      ),
    )
  }

  async function* deployBuildAfterReady(
    tgzPath: string,
    checksum: string,
    options: EnvOptions & {restart?: boolean; timeout?: number},
    protocolRev: number,
  ): AsyncGenerator<DeployEvent> {
    assertCanDeploy(protocolRev)
    const {restart: shouldRestart = true} = options
    const data = await readFile(tgzPath)

    let didRestart = false
    let paused = false
    try {
      // Freeze the device's JS runtime for the duration of the upload + install,
      // same as deploy(). A reboot implicitly resumes; otherwise RESUME fires in
      // the finally block. `didRestart` drives that, not `shouldRestart`.
      await sendExpectOk(buildRuntimePauseCommand(), 'runtime pause', JS_YIELD_TIMEOUT_MS)
      paused = true

      const {changed: envChanged, removed: envRemoved, diff} = await syncEnv(options, protocolRev)
      if (diff !== undefined) yield {type: 'env_diff', diff}
      if (envChanged.length > 0 || envRemoved.length > 0) {
        yield {type: 'env_changed', changed: envChanged, removed: envRemoved}
      }

      // Stream the .tgz as a single staged file, then verify + stage it for
      // install at the next boot. A checksum mismatch surfaces here, on the
      // wire; install failures surface after the restart below.
      yield {type: 'uploading_build'}
      await streamPutFile(DEVICE_BUILD_UPLOAD, data)
      await sendExpectOk(buildDeployBuildCommand(checksum), 'deploy build')

      if (shouldRestart) {
        yield {type: 'restarting'}
        lastSeenRestartSeq = readySeq
        lastRestartAt = Date.now()
        await transport.write(buildRestartCommand())
        didRestart = true

        // The boot reconcile installs the staged build, then restarts again
        // into the installed app; the first READY arrives after that second
        // boot. Read the recorded outcome back so a failed install fails the
        // deploy instead of silently leaving the old app running.
        // Deliberately not options.timeout: that bounds the initial connect
        // handshake, and a caller shortening it must not silently shrink the
        // install window (reboot + unpack-to-flash of the whole build).
        yield {type: 'installing'}
        await firstValueFrom(awaitReady$(INSTALL_READY_TIMEOUT_MS))
        let payload: Buffer | null = null
        try {
          payload = await sendExpectOk(
            buildDeployResultCommand(),
            'deploy result',
            JS_YIELD_TIMEOUT_MS,
          )
        } catch (err) {
          // Firmware predating CMD_DEPLOY_RESULT installed synchronously
          // before the restart and ignores unknown commands (no reply). The
          // device just answered READY, so a timeout here means old firmware,
          // not a wedge: fall back to the old report-success behavior.
          if (!(err instanceof DeviceTimeoutError)) throw err
        }
        if (payload !== null) {
          const result = parseDeployResultPayload(payload)
          if (result.status === 'fail') {
            throw new UserError(
              `install failed: ${result.reason}${result.detail ? ` (${result.detail})` : ''}`,
            )
          }
          if (result.status === 'none') {
            throw new UserError('install failed: device recorded no install outcome')
          }
        }
      }

      yield {type: 'complete', deployed: true, stats: {put: 1, kept: 0}}
    } finally {
      if (!didRestart) {
        if (paused) {
          try {
            await sendExpectOk(buildRuntimeResumeCommand(), 'runtime resume', JS_YIELD_TIMEOUT_MS)
          } catch {
            // Transport likely gone; session_end on device will resume.
          }
        } else {
          // The PAUSE went unanswered but is still queued on the device: it
          // takes effect whenever the blocking JS turn yields, freezing the
          // app with nobody left to resume it (session_end never fires over
          // USB-Serial/JTAG, which reports no EOF). Queue a RESUME behind it.
          // Not awaited — the device is by definition not answering yet.
          transport.write(buildRuntimeResumeCommand()).catch(() => {})
        }
      }
    }
  }

  // ── Erase app ──────────────────────────────────────────────────

  /** Erase the deployed app without going through the full deploy flow.
   * Sends CMD_DEPLOY_ERASE + CMD_DEPLOY_DONE directly, so the device wipes
   * its app dir and the DONE handler's stamp_checksums_manifest() silently
   * no-ops because the app dir no longer exists. Nothing gets staged or
   * written back. Optionally restarts the device afterwards. */
  async function eraseApp(options: {restart?: boolean} = {}): Promise<void> {
    const {restart: shouldRestart = true} = options
    await awaitReady()
    await sendExpectOk(buildDeployEraseCommand(), 'deploy erase')
    await sendExpectOk(buildDeployDoneCommand(), 'deploy done')
    if (shouldRestart) {
      lastSeenRestartSeq = readySeq
      lastRestartAt = Date.now()
      await transport.write(buildRestartCommand())
    }
  }

  /** Remove every file on the device, then restart it. */
  async function eraseAll(): Promise<void> {
    await awaitReady()
    await sendExpectOk(buildDeployEraseAllCommand(), 'erase all')
    lastSeenRestartSeq = readySeq
    lastRestartAt = Date.now()
    await transport.write(buildRestartCommand())
  }

  // ── Config ─────────────────────────────────────────────────────

  const config = {
    async list(): Promise<EnvEntry[]> {
      await awaitReady()
      const resp = await sendAndWait(buildConfigListCommand(), 'config list')
      if (resp.type === 'err') throw new UserError(`config list: ${resp.message}`)
      if (resp.type === 'config_entries') return resp.entries
      throw new Error(`config list: unexpected response type '${resp.type}'`)
    },

    async set(key: string, value: string, secret: boolean): Promise<void> {
      await awaitReady()
      await sendExpectOk(buildConfigSetCommand(key, value, secret), `config set '${key}'`)
    },

    async delete(key: string): Promise<void> {
      await awaitReady()
      await sendExpectOk(buildConfigDeleteCommand(key), `config delete '${key}'`)
    },
  }

  const kv = {
    async set(key: string, value: string, namespace: KvNamespace): Promise<void> {
      await awaitReady()
      await sendExpectOk(buildKvSetCommand(key, value, namespace), `kv set '${key}'`)
    },

    async delete(key: string, namespace: KvNamespace): Promise<void> {
      await awaitReady()
      await sendExpectOk(buildKvDeleteCommand(key, namespace), `kv delete '${key}'`)
    },
  }

  // ── File pull ──────────────────────────────────────────────────

  /** Send CMD_FS_GET and collect MSG_FS_CHUNK frames until the terminal
   * MSG_OK (or MSG_ERR) arrives. Returns the concatenated body. */
  async function fsGet(path: string): Promise<Buffer> {
    await awaitReady()
    type FsGetAcc = {chunks: Buffer[]; terminal: OkEvent | ErrEvent | null}
    const done = firstValueFrom(
      messages$.pipe(
        failOnDisconnect(`fs get '${path}'`),
        filter(
          (e): e is FsChunkEvent | OkEvent | ErrEvent =>
            e.type === 'fs_chunk' || e.type === 'ok' || e.type === 'err',
        ),
        scan<FsChunkEvent | OkEvent | ErrEvent, FsGetAcc>(
          (acc, e) => {
            if (e.type === 'fs_chunk') acc.chunks.push(e.data)
            else acc.terminal = e
            return acc
          },
          {chunks: [], terminal: null},
        ),
        first((acc): acc is FsGetAcc & {terminal: OkEvent | ErrEvent} => acc.terminal !== null),
        timeout(RESPONSE_TIMEOUT_MS),
      ),
    )
    // See sendAndWait: `done` can reject before the failed write does.
    done.catch(() => {})
    await transport.write(buildFsGetCommand(path))
    let result: FsGetAcc & {terminal: OkEvent | ErrEvent}
    try {
      result = await done
    } catch (err) {
      throw responseError(err, RESPONSE_TIMEOUT_MS, `fs get '${path}'`)
    }
    if (result.terminal.type === 'err') {
      throw new UserError(`fs get '${path}': ${result.terminal.message}`)
    }
    return Buffer.concat(result.chunks)
  }

  // ── Log reset ──────────────────────────────────────────────────

  /** Clear the on-device log files. The device suspends its logger,
   * deletes log.txt + log.txt.1, and reopens a fresh log — no restart. */
  async function logsReset(): Promise<void> {
    await awaitReady()
    await sendExpectOk(buildLogResetCommand(), 'log reset')
  }

  async function matterDecommission(): Promise<'done' | 'not-started'> {
    await awaitReady()
    const context = 'matter decommission'
    const resp = await sendAndWait(buildMatterDecommissionCommand(), context)
    if (resp.type === 'err') {
      if (resp.message === 'NotStarted') return 'not-started'
      throw new UserError(`${context}: ${resp.message}`)
    }
    if (resp.type !== 'ok') {
      throw new Error(`${context}: unexpected response type '${resp.type}'`)
    }
    // The device restarts by itself; skip the ready it sent before the reset.
    lastSeenRestartSeq = readySeq
    lastRestartAt = Date.now()
    return 'done'
  }

  /** Send a command nothing waits on. A failed write means the link is gone,
   * which messages$ reports as a disconnect, so the rejection adds nothing. */
  function send(frame: Buffer): void {
    transport.write(frame).catch(() => {})
  }

  // ── Public API ─────────────────────────────────────────────────

  return {
    messages$,
    ready$,
    awaitReady$,

    eval(code: string): void {
      send(buildEvalCommand(code))
    },

    directive(name: string): void {
      send(buildDirectiveCommand(name))
    },

    complete(partial: string): void {
      send(buildCompleteCommand(partial))
    },

    exit(): void {
      send(buildExitCommand())
    },

    deploy,
    deployBuild,
    eraseApp,
    eraseAll,
    config,
    kv,
    fsGet,
    logsReset,
    matterDecommission,

    restart(): void {
      // Mark the current ready cache as stale so the next awaitReady$
      // skips it and waits for a fresh post-restart MSG_READY.
      lastSeenRestartSeq = readySeq
      lastRestartAt = Date.now()
      send(buildRestartCommand())
    },

    close(): void {
      closed$.next()
      closed$.complete()
      sub?.unsubscribe()
      sub = undefined
      frameParser.flush()
    },
  }
}

// ── Frame → Event mapping ──────────────────────────────────────────

function frameToEvent(frame: Frame): ReplEvent | null {
  const msg = frameToMessage(frame)
  if (!msg) return null

  switch (msg.type) {
    case 'ready': {
      let chip: string | null = null
      let id: string | null = null
      let version: string | null = null
      let fw: string | undefined
      let name: string | undefined
      let nameRev: number | undefined
      let nameCorrupt: boolean | undefined
      let heapFree: number | undefined
      let systemFree: number | undefined
      let memReserved: number | undefined
      let board: string | undefined
      let features: string[] | undefined
      let natives: string[] | undefined
      let protocolRev: number | undefined
      try {
        const info = decodeCbor(msg.payload) as {
          chip?: string
          id?: string
          v?: string
          fw?: string
          name?: string
          heapFree?: number
          sysFree?: number
          memRes?: number
          board?: string
          features?: string[]
          natives?: string[]
          proto?: number
        }
        chip = info.chip ?? null
        id = info.id ?? null
        version = info.v ?? null
        fw = typeof info.fw === 'string' ? info.fw : undefined
        // The device reports name and revision as one JSON `[rev, name?]` pair,
        // so they can never arrive out of step.
        const state = decodeDeviceName(info.name)
        name = state.name
        nameRev = state.rev
        nameCorrupt = state.corrupt
        heapFree = typeof info.heapFree === 'number' ? info.heapFree : undefined
        systemFree = typeof info.sysFree === 'number' ? info.sysFree : undefined
        memReserved = typeof info.memRes === 'number' ? info.memRes : undefined
        board = typeof info.board === 'string' ? info.board : undefined
        features = Array.isArray(info.features)
          ? info.features.filter((f): f is string => typeof f === 'string')
          : undefined
        natives = Array.isArray(info.natives)
          ? info.natives.filter((n): n is string => typeof n === 'string')
          : undefined
        protocolRev = typeof info.proto === 'number' ? info.proto : undefined
      } catch {
        // ignore
      }
      return {
        type: 'ready',
        chip,
        id,
        version,
        fw,
        name,
        nameRev,
        nameCorrupt,
        heapFree,
        systemFree,
        memReserved,
        board,
        features,
        natives,
        protocolRev,
      }
    }
    case 'log':
    case 'warn':
    case 'error':
    case 'info':
    case 'debug':
    case 'result':
    case 'eval_error':
      return {type: msg.type, text: msg.payload.toString('utf-8')}
    case 'completions': {
      const result = parseCompletions(msg.payload)
      return result ? {type: 'completions', result} : null
    }
    case 'prompt':
      return {type: 'prompt', timing: msg.payload.toString('utf-8')}
    case 'ok':
      return {type: 'ok', payload: msg.payload}
    case 'err':
      return {type: 'err', message: msg.payload.toString('utf-8')}
    case 'checksum_result':
      // Payload: u8 match | u16le file_count (absent on older firmware)
      return {
        type: 'checksum_result',
        match: msg.payload.length > 0 && msg.payload[0] === 1,
        fileCount: msg.payload.length >= 3 ? msg.payload.readUInt16LE(1) : undefined,
      }
    case 'config_entries': {
      let entries: EnvEntry[] = []
      try {
        entries = decodeCbor(msg.payload) as EnvEntry[]
      } catch {
        // ignore
      }
      return {type: 'config_entries', entries}
    }
    case 'test': {
      try {
        const data = JSON.parse(msg.payload.toString('utf-8')) as Record<string, unknown>
        return {type: 'test', data}
      } catch {
        return null
      }
    }
    case 'fs_chunk':
      return {type: 'fs_chunk', data: msg.payload}
    case 'manifest_done':
      return {type: 'manifest_done'}
    default:
      return null
  }
}
