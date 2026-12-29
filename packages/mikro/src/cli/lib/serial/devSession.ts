import {
  catchError,
  concat,
  defer,
  EMPTY,
  firstValueFrom,
  ignoreElements,
  map,
  merge,
  type Observable,
  of,
  shareReplay,
  startWith,
  Subject,
  switchMap,
  tap,
  throttle,
  throwError,
  timer,
} from 'rxjs'
import {exhaustMapWithTrailing} from 'rxjs-exhaustmap-with-trailing'

import type {LogLevel, Minifier, MinifyLevel} from '../../../_exports/index.ts'
import {build, type BuildFeatures} from '../build.ts'
import {writeDevManifest} from '../configSchema.ts'
import {
  collectFiles,
  type DeviceEnv,
  loadDeviceEnv,
  loadEnvFiles,
  validateNvsKeys,
} from '../deploy.ts'
import {formatDeployEvent} from '../deployProgress.ts'
import {formatDuplicatePackagesNotice} from '../duplicatePackages.ts'
import {type EnvPolicy, formatEnvDiff, planEnv} from '../envSync.ts'
import {UserError} from '../errorMessage.ts'
import {missingFeaturesError} from '../featureGate.ts'
import {FirmwareIncompatibleError} from '../firmwareCompat.ts'
import {getDevBuildDir, resolveProjectRoot} from '../projectRoot.ts'
import {getPredeployCommands, runHooks} from '../runHooks.ts'
import {type DeployEvent, DeviceTimeoutError, type ReplSession} from '../session.ts'
import {createWatcher} from '../watcher.ts'
import type {ReplHandle} from './replStateMachine.ts'

// ── Types ──────────────────────────────────────────────────

export type DevStatus =
  | {type: 'building'}
  | {type: 'rebuilding'}
  | {type: 'checking'; command: string}
  | {type: 'deploying'; event: DeployEvent}
  | {type: 'watching'}
  | {type: 'error'; message: string}

export interface DevSessionState {
  status: DevStatus
}

export interface DevSessionHandle {
  state$: Observable<DevSessionState>
  close(): void
}

interface Trigger {
  force: boolean
  isInitial: boolean
}

// ── Factory ────────────────────────────────────────────────

export function createDevSession(options: {
  session: ReplSession
  entry: string
  forceDeploy: boolean
  minify: boolean
  bytecode: boolean
  watch: boolean
  /** Skip package.json `mikro.predeploy` hooks. */
  noHooks?: boolean
  /** REPL handle for the Ink-mode UI. Omit in agent mode. When present, the
   *  dev session drives the status line, disables the prompt during deploy,
   *  and subscribes to `repl.deploys$` for Ctrl+S triggers. */
  repl?: ReplHandle
  /** Extra deploy trigger source (e.g. an agent-mode stdin 'deploy' command).
   *  Merged with `repl?.deploys$` if both are present. */
  externalDeploys$?: Observable<{force: boolean}>
  /** Called with the duplicate-package notice when there is no `repl` to log it
   *  to: on the first build that has one, then only when the duplicates change. */
  onNotice?: (notice: string) => void
  /** Called with `env_changed`, and with `env_diff` when the difference is new.
   *  `state$` can skip these while it throttles `checking`. */
  onEnvEvent?: (event: DeployEvent) => void
  minifier?: Minifier
  minifyLevel?: MinifyLevel
  logLevel?: LogLevel
  envFile?: readonly string[]
  /** `compare` is for a device, where the `envFile` files are still written. */
  envPolicy: EnvPolicy
  /** Drives `MIKRO_ENV` and the `.env.<mode>` file picked up by
   *  `loadEnvFiles`. `mikro dev` passes `'development'` (default);
   *  `mikro sim dev` passes `'simulator'`. */
  mode?: string
}): DevSessionHandle {
  const {
    session,
    repl,
    externalDeploys$,
    onNotice,
    onEnvEvent,
    entry,
    forceDeploy,
    minify,
    bytecode,
    watch,
    noHooks,
    minifier,
    minifyLevel,
    logLevel,
    envFile,
    envPolicy,
    mode = 'development',
  } = options
  const buildDir = getDevBuildDir()
  const watchDir = process.cwd()
  const projectRoot = resolveProjectRoot()

  const watcher = watch ? createWatcher(watchDir) : null

  // Pre-deploy hooks gate each deploy. A trigger fires `hookStage$`, which
  // runs `mikro.predeploy` commands from package.json; on success it feeds
  // `deployNow$`, which is serialized by `exhaustMapWithTrailing` into the
  // real build+upload. `switchMap` on the hook stream means a fresh save
  // during a running `tsc`/`eslint` aborts the in-flight hook and restarts.
  // Build+upload itself is not cancelable — aborting a partial flash would
  // leave the device in an inconsistent state.
  const deployNow$ = new Subject<Trigger>()

  function hookStage$(trigger: Trigger): Observable<DevSessionState> {
    // Re-read package.json per trigger so edits to `mikro.predeploy` are
    // picked up without restarting the dev session.
    let commands: readonly string[]
    try {
      commands = noHooks ? [] : getPredeployCommands(projectRoot)
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err)
      repl?.setError(message)
      return of({status: {type: 'error', message}} satisfies DevSessionState)
    }

    const advanceToDeploy$ = defer(() => {
      deployNow$.next(trigger)
      return EMPTY as Observable<DevSessionState>
    })

    const firstCommand = commands[0]
    if (firstCommand === undefined) return advanceToDeploy$

    const decoder = new TextDecoder()
    // Accumulate hook output so a failure can pin it into the footer
    // alongside the summary line. Captured per-run via defer so every
    // subscription gets a fresh buffer.
    return defer(() => {
      let output = ''
      return concat(
        of({status: {type: 'checking', command: firstCommand}} satisfies DevSessionState),
        runHooks(commands, projectRoot).pipe(
          tap((event) => {
            if (event.type === 'start') {
              repl?.setDeployStatus(`Checking: ${event.command}`)
            } else if (event.type === 'stdout' || event.type === 'stderr') {
              output += decoder.decode(event.chunk, {stream: true})
              // In agent/no-repl mode, stream chunks to stderr so
              // output is still visible live.
              if (!repl) process.stderr.write(event.chunk)
            }
          }),
          ignoreElements(),
        ),
        advanceToDeploy$,
      ).pipe(
        tap({subscribe: () => repl?.setDisabled(true)}),
        catchError((err: unknown) => {
          const message = err instanceof Error ? err.message : String(err)
          const trimmed = output.trimEnd()
          const pinned = trimmed.length > 0 ? `${trimmed}\n\n${message}` : message
          repl?.setFooterError(pinned)
          repl?.setDisabled(false)
          return of({status: {type: 'error', message}} satisfies DevSessionState)
        }),
      )
    })
  }

  // Every save rebuilds: repeat the duplicate-package notice only when it changes.
  let lastNotice: string | undefined
  // The same for how .env differs from the device.
  let lastEnvNotice: string | undefined
  // The `--env-file` variables last written to the device.
  let writtenEnv: string | undefined

  function reportEnvDiff(event: DeployEvent & {type: 'env_diff'}, env: DeviceEnv) {
    // Named files are written when `mikro dev` starts, so it already has them.
    const fix = env.policy === 'mirror' ? 'restart mikro dev' : `mikro dev ${env.writeOptions}`
    const notice = formatEnvDiff(event.diff, env.files, fix)
    if (notice !== undefined && notice.text !== lastEnvNotice) {
      repl?.logEvent(notice)
      onEnvEvent?.(event)
    }
    lastEnvNotice = notice?.text
  }

  function buildAndDeploy$(trigger: Trigger): Observable<DevSessionState> {
    const buildStatus: DevStatus = trigger.isInitial ? {type: 'building'} : {type: 'rebuilding'}
    let notice: string | undefined
    let features: BuildFeatures | undefined

    return concat(
      // Build phase
      of({status: buildStatus} satisfies DevSessionState),
      // Dev-watch is always the development config env, regardless of which
      // `.env.<mode>` file `mode` selects.
      build(entry, buildDir, {
        minify,
        bytecode,
        minifier,
        minifyLevel,
        logLevel,
        env: 'development',
      }).pipe(
        tap({
          next: (event) => {
            if (event.type === 'features') features = event
            if (event.type === 'duplicatePackages') {
              notice = formatDuplicatePackagesNotice(event.packages)
            }
          },
          complete: () => {
            if (notice !== undefined && notice !== lastNotice) {
              if (repl) repl.logEvent({type: 'warn', text: notice})
              else onNotice?.(notice)
            }
            lastNotice = notice
          },
        }),
        ignoreElements(),
        // Name the phase: the device was already restarted above, so without
        // this the boot log reads as if the deploy went through.
        catchError((err: unknown) => {
          const detail = err instanceof Error ? err.message : String(err)
          return throwError(() => new Error(`Build failed:\n${detail}`))
        }),
      ),

      // Deploy phase
      defer(async () => {
        // Same gate as `mikro deploy`: refuse to ship an app whose static
        // imports need a firmware feature the device lacks. The ready
        // handshake is cached, so session.deploy below reuses it.
        const ready = await firstValueFrom(session.awaitReady$())
        const gateError = missingFeaturesError(features, ready)
        if (gateError !== undefined) throw new UserError(gateError)
        // The manifest (for ota.config()'s defaults) rides the file sync.
        await writeDevManifest({projectRoot, buildDir})
        const files = await collectFiles(buildDir)
        const envOptions = {cwd: projectRoot, mode, envFile}
        if (envPolicy === 'mirror') {
          const env = planEnv(await loadEnvFiles(envOptions), mode, 'mirror')
          validateNvsKeys(env.envVars ?? [])
          return {files, env}
        }
        const deviceEnv = await loadDeviceEnv(envOptions)
        const {vars, policy} = deviceEnv
        // Written once, then only when edited: a save must not undo `/env`.
        const contents = JSON.stringify(vars)
        const writing = policy === 'mirror' && contents !== writtenEnv ? contents : undefined
        const env = planEnv(vars, mode, writing === undefined ? 'compare' : 'mirror')
        return {files, env, writing, deviceEnv}
      }).pipe(
        switchMap(({files, env, writing, deviceEnv}) => {
          const options = {
            files,
            ...env,
            force: forceDeploy || trigger.force,
            restart: true,
          }
          return session.deploy(options).pipe(
            tap((event) => {
              if (event.type === 'env_diff' && deviceEnv) reportEnvDiff(event, deviceEnv)
              if (event.type === 'env_changed') onEnvEvent?.(event)
              if (writing === undefined) return
              if (event.type === 'env_changed') {
                repl?.logEvent({type: 'info', text: formatDeployEvent(event)!})
              }
              if (event.type === 'complete') writtenEnv = writing
            }),
            // Throttle only `checking` events so fast checksum scans don't flicker;
            // other event types pass through instantly via EMPTY.
            throttle((event) => (event.type === 'checking' ? timer(80) : EMPTY), {
              leading: true,
              trailing: true,
            }),
            tap((event) => {
              if (!repl) return
              const msg =
                event.type === 'checking'
                  ? `Checking [${event.index + 1}/${event.total}] ${event.file}`
                  : formatDeployEvent(event)
              if (msg !== null) repl.setDeployStatus(msg)
            }),
            map((event): DevSessionState => ({status: {type: 'deploying', event}})),
          )
        }),
      ),

      // Done
      of({status: {type: 'watching'}} satisfies DevSessionState),
    ).pipe(
      tap({
        subscribe: () => repl?.setDisabled(true),
        complete: () => repl?.setDisabled(false),
      }),
      catchError((err: unknown) => {
        const message = err instanceof Error ? err.message : String(err)
        // The REPL handshake driver already surfaces firmware-incompat
        // errors; suppress here to avoid printing the same message twice.
        if (!(err instanceof FirmwareIncompatibleError)) {
          // Device timeouts already surface in the REPL footer (with the
          // troubleshooting link inlined); suppress the scrollback dup so
          // the same line doesn't appear twice. Other deploy failures
          // (build errors, hook stderr, MSG_ERR responses) still log.
          repl?.setError(message, {suppressLogEntry: err instanceof DeviceTimeoutError})
        }
        repl?.setDisabled(false)
        return of({status: {type: 'error', message}} satisfies DevSessionState)
      }),
    )
  }

  // External triggers: file changes (if watching) and explicit deploys
  // (Ctrl+S via repl, or agent-mode stdin command).
  const fileTriggers$: Observable<Trigger> = watcher
    ? watcher.changes$.pipe(map(() => ({force: false, isInitial: false})))
    : EMPTY
  const deployTriggers$ =
    repl && externalDeploys$
      ? merge(repl.deploys$, externalDeploys$)
      : (repl?.deploys$ ?? externalDeploys$ ?? EMPTY)
  const explicitTriggers$ = deployTriggers$.pipe(
    map((t): Trigger => ({force: t.force, isInitial: false})),
  )

  // Initial trigger injected at subscription time. Concat ensures it fires
  // before any external trigger is processed. We also issue a one-shot
  // `session.restart()` here so the device boots fresh and emits MSG_READY
  // — the REPL's `ready` transition would otherwise ride on the deploy
  // path's awaitReady$, leaving the session stuck in 'connecting' (with
  // troubleshooting UI) whenever a hook failure short-circuits the deploy.
  let hasKickedReady = false
  const initialTrigger$: Observable<Trigger> = defer(() => {
    if (!hasKickedReady) {
      hasKickedReady = true
      session.restart()
    }
    return of<Trigger>({force: forceDeploy, isInitial: true})
  })
  const triggers$ = concat(initialTrigger$, merge(fileTriggers$, explicitTriggers$))

  // Hook phase is cancelable via switchMap: a new save mid-`tsc` aborts the
  // in-flight hook run and restarts with the latest files. On success, the
  // trigger is pushed into deployNow$ for the (non-cancelable) build+upload.
  const hookPhase$ = triggers$.pipe(switchMap((trigger) => hookStage$(trigger)))

  // Build+upload phase: exhaust-with-trailing so rapid triggers during a
  // running deploy coalesce into a single trailing rerun.
  const deployPhase$ = deployNow$.pipe(
    exhaustMapWithTrailing((trigger) => buildAndDeploy$(trigger)),
  )

  // Order matters in the merge: deployPhase$ subscribes to deployNow$ before
  // hookPhase$ starts emitting, so a synchronous `deployNow$.next(...)` from
  // a no-hooks initial trigger isn't dropped.
  const state$ = merge(deployPhase$, hookPhase$).pipe(
    startWith({status: {type: 'building'}} satisfies DevSessionState),
    shareReplay({bufferSize: 1, refCount: true}),
  )

  return {
    state$,
    close() {
      watcher?.close()
      deployNow$.complete()
    },
  }
}
