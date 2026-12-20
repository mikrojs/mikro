import * as pathlib from 'node:path'

import type {InferValue} from '@optique/core/parser'
import {useEffect, useState} from 'react'
import {firstValueFrom, lastValueFrom, tap} from 'rxjs'

import {DevicePicker} from '../components/DevicePicker.tsx'
import type {PortInfo} from '../hooks/useDevices.ts'
import {agentEmit, agentResult, isAgentMode} from '../lib/agent.ts'
import {clearStaleConfigState} from '../lib/configSchema.ts'
import {loadEnvFiles, validateNvsKeys} from '../lib/deploy.ts'
import {formatDeployEvent} from '../lib/deployProgress.ts'
import {UserError} from '../lib/errorMessage.ts'
import {useExitKeys} from '../lib/exitKeys.tsx'
import {agentFeatures, missingFeaturesError} from '../lib/featureGate.ts'
import {FirmwareIncompatibleError} from '../lib/firmwareCompat.ts'
import {flashFirmware} from '../lib/flashFirmware.ts'
import {formatSize} from '../lib/formatSize.ts'
import {parseLogLevel, parseMinifier, parseMinifyLevel} from '../lib/parseMinifier.ts'
import {detectPreferredPm, rerunCommand} from '../lib/pkgManager.ts'
import {getMikroDir, resolveProjectRoot} from '../lib/projectRoot.ts'
import {getPredeployCommands, runHooks} from '../lib/runHooks.ts'
import {FirmwareGate} from '../lib/serial/FirmwareGate.tsx'
import {InkReplConsole} from '../lib/serial/InkReplConsole.tsx'
import {openSession} from '../lib/serial/openSession.ts'
import type {ConnectReplOptions, ReplSession} from '../lib/session.ts'
import type {args} from './deploy.args.ts'
import {packProject} from './ota/pack.ts'

type Props = {
  args: InferValue<typeof args>
}

/**
 * Non-Ink deploy: runs as a plain async function. With `--console`, returns
 * the session + devicePath so the caller can attach `InkReplConsole`; the
 * session is intentionally not closed here in that case — the Ink-mode
 * REPL owns it for its lifetime and cleanup happens on `process.exit`.
 */
export async function run(
  config: InferValue<typeof args>,
  options: {compat?: ConnectReplOptions['compat']} = {},
): Promise<{session: ReplSession; devicePath: string} | null> {
  const doRestart = !config.noRestart
  const jsonOutput = config.json === true || isAgentMode(config.agent)
  // eslint-disable-next-line no-console
  const log = jsonOutput ? () => {} : (msg: string) => console.error(msg)

  // Run pre-deploy hooks (tsc, eslint, etc.) declared in package.json.
  if (config.noHooks !== true) {
    const projectRoot = resolveProjectRoot()
    const commands = getPredeployCommands(projectRoot)
    if (commands.length > 0) {
      log(`Running ${commands.length} pre-deploy hook(s)…`)
      await lastValueFrom(
        runHooks(commands, projectRoot).pipe(
          tap((event) => {
            if (event.type === 'start') log(`  $ ${event.command}`)
            else if (event.type === 'stdout' || event.type === 'stderr') {
              process.stderr.write(event.chunk)
            }
          }),
        ),
        {defaultValue: undefined},
      )
    }
  }

  // Build + pack into an OTA build. A deploy stages the whole `.tgz` on the
  // device; the boot reconcile installs it on a clean heap after the restart
  // below. `mikro dev` keeps the per-file incremental path.
  const artifact = await packProject({
    // Scratch on the way to the device, not a deliverable: it belongs in
    // .mikro/, under one fixed name so repeated deploys do not pile up a
    // tarball per version. Only `mikro ota pack` writes to the project root.
    out: pathlib.join(getMikroDir(), 'deploy.tgz'),
    entry: config.entry,
    log,
    minify: !config.noMinify,
    minifier: parseMinifier(config.minifier),
    minifyLevel: parseMinifyLevel(config.minifyLevel),
    logLevel: parseLogLevel(config.logLevel),
  })
  log(`Packed build: ${formatSize(artifact.size)} (${formatSize(artifact.unpackedSize)} unpacked)`)

  // Load env vars
  const envVars = [
    {key: 'MIKRO_ENV', value: 'production', secret: false},
    ...(await loadEnvFiles({
      cwd: resolveProjectRoot(),
      mode: 'production',
      envFile: config.env,
      noAutoEnv: config.noAutoEnv === true,
    })),
  ]
  validateNvsKeys(envVars)
  if (envVars.length > 0) {
    const envCount = envVars.filter((v) => !v.secret).length
    const secretCount = envVars.filter((v) => v.secret).length
    if (envCount > 0) log(`Loaded ${envCount} env variable(s)`)
    if (secretCount > 0) log(`Loaded ${secretCount} secret(s)`)
  }

  // Connect to device
  const handles = await openSession({
    port: config.port,
    recover: config.recover === true,
    compat: options.compat,
    onConnecting: (path) => {
      log(`Connecting to ${path}…`)
      if (config.recover) log('Triggering safe mode…')
    },
  })
  const {session, devicePath} = handles

  try {
    // Gate on the device's firmware features before anything ships: an app
    // whose static imports need a feature the firmware lacks would only fail
    // at import time on the device. Legacy firmware reports no feature set
    // and is never gated. The ready handshake is cached, so this does not
    // add a round-trip for deployBuild below.
    const ready = await firstValueFrom(session.awaitReady$())
    const gateError = missingFeaturesError(artifact.features, ready)
    if (gateError !== undefined) throw new UserError(gateError)

    // A cable deploy replaces the install cycle the config-pairing state
    // describes, and the trial accounting is not version-aware: a leftover
    // trial would burn boots (and roll a document back) under the new app.
    // The delivered document itself stays: its version stamp makes it inert
    // across a version bump, and a registry re-serves it either way.
    await clearStaleConfigState(session.kv)
    const last = await lastValueFrom(
      session
        .deployBuild(artifact.outPath, artifact.checksum, {
          envVars,
          restart: doRestart,
        })
        .pipe(
          tap((event) => {
            if (jsonOutput) {
              // Same event as the per-file deploys, naming the local tarball
              // (the result's build.path) rather than the device staging path.
              if (event.type === 'uploading_build') {
                agentEmit({type: 'deploy_uploading', file: artifact.outPath, index: 0, total: 1})
              }
              return
            }
            const msg = formatDeployEvent(event)
            if (msg !== null) log(`  ${msg}`)
          }),
        ),
    )
    if (last.type !== 'complete') throw new Error('Deploy did not complete')
  } catch (err) {
    // Non-interactive reflash: the Ink path is gated by FirmwareGate, so a
    // FirmwareIncompatibleError only reaches here in headless modes
    // (--json / --agent / no TTY). Flash CLI-matched firmware when --yes was
    // passed; otherwise rethrow and let the caller surface the error.
    if (err instanceof FirmwareIncompatibleError && config.yes === true) {
      handles.close()
      // Never flash the bundled build over a device reporting custom firmware,
      // even with --yes: that silently reverts its sdkconfig and drops its
      // native modules. The error message already carries the rebuild hint.
      if (err.customFw !== undefined) throw err
      log('Device firmware is incompatible with this CLI. Flashing CLI-matched firmware…')
      // The pack already loaded mikro.config.ts; its board steers which
      // firmware the reflash targets, same as `mikro flash` without --board.
      await flashFirmware({
        port: devicePath,
        configBoard: artifact.configBoard,
        deviceFeatures: err.features,
        deviceBoard: err.deviceBoard,
        deviceChip: err.device.chip,
        deviceFw: err.device.fw,
        onProgress: (m) => log(m),
      })
      const pm = await detectPreferredPm()
      log(`Firmware updated. Re-run ${rerunCommand(pm)}.`)
      process.exit(0)
    }
    throw err
  } finally {
    if (!config.console) handles.close()
  }

  if (jsonOutput) {
    agentResult(
      'deploy',
      {
        device: devicePath,
        // With --no-restart the build is only staged; it installs at the
        // next device boot, whenever that is.
        staged: !doRestart,
        build: {
          path: artifact.outPath,
          checksum: artifact.checksum,
          size: artifact.size,
        },
        duplicatePackages: artifact.duplicatePackages,
        // Omitted when the build needs no features.
        features: agentFeatures(artifact.features),
      },
      [
        {command: `mikro console -p ${devicePath}`, description: 'Connect to device console'},
        {command: 'mikro deploy --console', description: 'Deploy and attach console'},
        {command: `mikro env list -p ${devicePath}`, description: 'List device env vars'},
      ],
    )
  } else if (doRestart) {
    log(`Deployed build to ${devicePath}`)
  } else {
    log(`Staged build on ${devicePath}; installs at the next device boot`)
  }

  if (config.console) {
    return {session, devicePath}
  }
  return null
}

/**
 * Ink component for deploy with interactive device selection.
 * Handles both plain deploy and --console mode.
 */
export default function Deploy(props: Props) {
  const {args: config} = props

  return (
    <DevicePicker port={config.port}>
      {(device) => (
        <FirmwareGate devicePath={device.path} command="deploy" yes={config.yes === true}>
          {(compat) => <DeployInner config={config} device={device} compat={compat} />}
        </FirmwareGate>
      )}
    </DevicePicker>
  )
}

function DeployInner({
  config,
  device,
  compat,
}: {
  config: InferValue<typeof args>
  device: PortInfo
  compat: ConnectReplOptions['compat']
}) {
  const [session, setSession] = useState<ReplSession | null>(null)
  const [error, setError] = useState<string | null>(null)

  useEffect(() => {
    run({...config, port: device.path}, {compat}).then(
      (result) => {
        if (result) setSession(result.session)
        else process.exit(0)
      },
      (err) => {
        setError(err instanceof Error ? err.message : String(err))
      },
    )
  }, [config, device.path, compat])

  // Exit while the deploy is still running (no REPL yet).
  useExitKeys(!session)

  // Exit-on-error as a side effect, not inside render. Calling console.error
  // + process.exit during render triggers React's "nested component updates
  // from render" warning because Ink re-renders in response to stderr writes
  // and the scheduled exit.
  useEffect(() => {
    if (!error) return
    // eslint-disable-next-line no-console
    console.error(`Error: ${error}`)
    process.exit(1)
  }, [error])

  if (error) return null
  if (!session) return null

  return <InkReplConsole session={session} devicePath={device.path} />
}
