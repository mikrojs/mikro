/* eslint-disable no-console */
import * as pathlib from 'node:path'

import {lastValueFrom, tap} from 'rxjs'

import {agentEmit, agentError, agentResult, isAgentMode} from '../../lib/agent.ts'
import {build} from '../../lib/build.ts'
import {writeDevManifest} from '../../lib/configSchema.ts'
import {collectFiles, loadEnvFiles} from '../../lib/deploy.ts'
import {emitEnvEvent, formatDeployEvent} from '../../lib/deployProgress.ts'
import {planEnv} from '../../lib/envSync.ts'
import {openSim} from '../../lib/openSim.ts'
import {parseMinifier, parseMinifyLevel} from '../../lib/parseMinifier.ts'
import {getDevBuildDir, resolveProjectRoot} from '../../lib/projectRoot.ts'
import {resolveEntry} from '../../lib/resolveEntry.ts'
import {SimAlreadyRunningError} from '../../lib/simPid.ts'

interface RunConfig {
  entry?: string
  env?: readonly string[]
  erase?: boolean
  noRestart?: boolean
  noMinify?: boolean
  minifier?: string
  minifyLevel?: string
  noBytecode?: boolean
  json?: boolean
  agent?: boolean
}

export async function run(config: RunConfig): Promise<void> {
  const entry = resolveEntry(config.entry)
  const buildDir = getDevBuildDir()
  const minify = !config.noMinify
  const minifier = parseMinifier(config.minifier)
  const minifyLevel = parseMinifyLevel(config.minifyLevel)
  const bytecode = !config.noBytecode
  const doErase = config.erase === true
  const doRestart = !config.noRestart
  const jsonOutput = config.json === true || isAgentMode(config.agent)
  const log = jsonOutput ? () => {} : (msg: string) => console.error(msg)

  try {
    log('Building…')
    await lastValueFrom(
      build(entry, buildDir, {minify, bytecode, minifier, minifyLevel, env: 'development'}),
      {defaultValue: undefined},
    )

    // Same as `mikro deploy`/`mikro dev`: the manifest rides the file sync, so
    // ota.config() reads the same defaults in the simulator.
    await writeDevManifest({projectRoot: resolveProjectRoot(), buildDir})
    const files = await collectFiles(buildDir)
    const totalBytes = files.reduce((sum, f) => sum + f.data.length, 0)
    log(`Built ${files.length} file(s), ${totalBytes} bytes total`)

    const env = planEnv(
      await loadEnvFiles({
        cwd: resolveProjectRoot(),
        mode: 'simulator',
        envFile: config.env,
      }),
      'simulator',
      'mirror',
    )

    log('Connecting to simulator…')
    const {session, transport} = await openSim({startDir: pathlib.dirname(entry)})

    try {
      const last = await lastValueFrom(
        session.deploy({files, ...env, erase: doErase, restart: doRestart}).pipe(
          tap((event) => {
            if (jsonOutput) {
              if (event.type === 'uploading' || event.type === 'checking') {
                agentEmit({
                  type: `deploy_${event.type}`,
                  file: event.file,
                  index: event.index,
                  total: event.total,
                })
              }
              emitEnvEvent(event)
              return
            }
            const msg = formatDeployEvent(event)
            if (msg !== null) log(`  ${msg}`)
          }),
        ),
      )
      if (last.type !== 'complete') throw new Error('Deploy did not complete')
    } finally {
      session.close()
      transport.close()
    }

    if (jsonOutput) {
      agentResult(
        'sim deploy',
        {
          device: 'simulator',
          files: files.map((f) => ({path: f.path, size: f.data.length})),
          totalBytes,
        },
        [
          {command: 'mikro sim repl', description: 'Open a REPL on the simulator'},
          {command: 'mikro sim env list', description: 'List simulator env vars'},
        ],
      )
    } else {
      log(`Deployed ${files.length} file(s) to simulator`)
    }
  } catch (err) {
    if (err instanceof SimAlreadyRunningError) {
      if (jsonOutput) {
        agentError('sim deploy', err.message, {
          fix: 'Stop the running sim (Ctrl-C in that terminal), then retry.',
        })
      } else {
        console.error(`Error: ${err.message}`)
      }
      process.exit(1)
    }
    throw err
  }
}
