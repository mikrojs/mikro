import {mkdirSync, mkdtempSync, realpathSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {filter, firstValueFrom, of, Subject} from 'rxjs'
import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import type {EnvPolicy} from '../envSync.ts'
import {createDevSession, type DevSessionHandle} from '../serial/devSession.ts'
import type {ReplHandle} from '../serial/replStateMachine.ts'
import type {
  DeployEvent,
  DeployOptions,
  EnvDiff,
  ReadyEvent,
  ReplEvent,
  ReplSession,
} from '../session.ts'

describe('dev session', () => {
  let originalCwd: string
  let tempDir: string
  let handle: DevSessionHandle | undefined

  beforeEach(() => {
    originalCwd = process.cwd()
    tempDir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'dev-gate-')))
    writeFileSync(
      pathlib.join(tempDir, 'package.json'),
      JSON.stringify({name: 'fixture', version: '0.0.0', type: 'module', main: './app/main.ts'}),
    )
    mkdirSync(pathlib.join(tempDir, 'app'), {recursive: true})
    process.chdir(tempDir)
  })

  afterEach(() => {
    handle?.close()
    handle = undefined
    process.chdir(originalCwd)
    rmSync(tempDir, {recursive: true, force: true})
  })

  /** Session that answers the gate's handshake with `ready` and marks any
   * deploy attempt with a sentinel error, so a test can tell whether the
   * gate stopped the run before the deploy. */
  function gateSession(ready: Partial<ReadyEvent>): ReplSession {
    return {
      messages$: new Subject<ReplEvent>().asObservable(),
      ready$: new Subject<ReadyEvent>().asObservable(),
      awaitReady$: () =>
        of({type: 'ready', chip: 'esp32c6', id: null, version: null, ...ready} as ReadyEvent),
      deploy() {
        throw new Error('deploy called')
      },
      restart() {},
      close() {},
    } as unknown as ReplSession
  }

  /** The message the first build-and-deploy attempt ends with. */
  async function firstError(session: ReplSession): Promise<string> {
    handle = createDevSession({
      session,
      entry: 'app/main.ts',
      forceDeploy: false,
      minify: false,
      bytecode: false,
      watch: false,
      noHooks: true,
      envPolicy: 'compare',
    })
    const state = await firstValueFrom(
      handle.state$.pipe(filter((s) => s.status.type === 'error' || s.status.type === 'watching')),
    )
    return state.status.type === 'error' ? state.status.message : 'no error'
  }

  it('refuses to deploy an app needing a feature the device lacks', async () => {
    writeFileSync(pathlib.join(tempDir, 'app', 'main.ts'), `import 'mikro/ble'\n`)
    const message = await firstError(gateSession({board: 'esp32c6-generic', features: ['wifi']}))
    expect(message).toMatch(/- ble: imported as mikro\/ble.*esp32c6-generic/s)
  })

  it('skips the gate on legacy firmware (no features reported)', async () => {
    writeFileSync(pathlib.join(tempDir, 'app', 'main.ts'), `import 'mikro/ble'\n`)
    // Reaching the deploy sentinel proves the gate let the deploy through.
    expect(await firstError(gateSession({}))).toBe('deploy called')
  })

  describe('env', () => {
    const DIFF: EnvDiff = {missing: [], different: ['URL'], unknown: ['TOKEN'], extra: []}

    /** Dev session over a device that reports `DIFF` until variables are
     *  written, with the console's log and Ctrl+S trigger. `agent` runs it
     *  without a console, collecting the env events instead. */
    function startDev({
      envFile,
      envPolicy = 'compare',
      agent = false,
    }: {envFile?: string; envPolicy?: EnvPolicy; agent?: boolean} = {}) {
      writeFileSync(pathlib.join(tempDir, 'app', 'main.ts'), `console.log(1)\n`)
      writeFileSync(pathlib.join(tempDir, '.env'), 'TOKEN=s\n# @no-secret\nURL=a\n')
      const deploys: DeployOptions[] = []
      const session = {
        ...gateSession({}),
        deploy(options: DeployOptions) {
          deploys.push(options)
          return of<DeployEvent[]>(
            {type: 'checking', file: '/app/main.js', index: 0, total: 1},
            options.pruneEnv === true
              ? {type: 'env_changed', changed: ['TOKEN', 'URL'], removed: ['OLD']}
              : {type: 'env_diff', diff: DIFF},
            {type: 'complete', deployed: true, stats: {put: 1, kept: 0}},
          )
        },
      } as unknown as ReplSession
      const deploys$ = new Subject<{force: boolean}>()
      const logged: string[] = []
      const envEvents: string[] = []
      const repl = {
        deploys$,
        setDisabled() {},
        setDeployStatus() {},
        setError(message: string) {
          logged.push(message)
        },
        logEvent: (event: {text: string}) => logged.push(event.text),
      } as unknown as ReplHandle
      handle = createDevSession({
        session,
        ...(agent
          ? {externalDeploys$: deploys$, onEnvEvent: (e: DeployEvent) => envEvents.push(e.type)}
          : {repl}),
        entry: 'app/main.ts',
        forceDeploy: false,
        minify: false,
        bytecode: false,
        watch: false,
        noHooks: true,
        envFile: envFile === undefined ? [] : [envFile],
        envPolicy,
      })
      let settled = 0
      const sub = handle.state$.subscribe((s) => {
        if (s.status.type === 'watching' || s.status.type === 'error') settled++
      })
      const settle = (n: number) => vi.waitFor(() => expect(settled).toBe(n), {timeout: 10_000})
      const written = () => deploys.map((d) => d.envVars!.map((v) => v.key))
      return {deploys, deploys$, envEvents, logged, settle, sub, written}
    }

    it('writes only MIKRO_ENV and reports an unchanged difference once', async () => {
      const dev = startDev()
      await dev.settle(1)
      dev.deploys$.next({force: false})
      await dev.settle(2)

      expect(dev.written()).toEqual([['MIKRO_ENV'], ['MIKRO_ENV']])
      expect(dev.logged).toHaveLength(1)
      expect(dev.logged[0]).toContain('URL')
      expect(dev.logged[0]).toContain('mikro dev --env-file')
      dev.sub.unsubscribe()
    })

    it('writes a named file on the first deploy, then only when it is edited', async () => {
      const envFile = pathlib.join(tempDir, '.env')
      const dev = startDev({envFile})
      await dev.settle(1)
      expect(dev.logged).toEqual(['Env updated: +TOKEN +URL -OLD'])

      dev.deploys$.next({force: false})
      await dev.settle(2)
      writeFileSync(envFile, 'TOKEN=changed\n# @no-secret\nURL=a\n')
      dev.deploys$.next({force: false})
      await dev.settle(3)

      const all = ['MIKRO_ENV', 'TOKEN', 'URL']
      expect(dev.written()).toEqual([all, ['MIKRO_ENV'], all])
      expect(dev.deploys.map((d) => d.pruneEnv)).toEqual([true, undefined, true])
      dev.sub.unsubscribe()
    })

    it('names the files, and a fix that works, after /env changed a variable', async () => {
      const dev = startDev({envFile: pathlib.join(tempDir, '.env')})
      await dev.settle(1)
      dev.logged.length = 0
      dev.deploys$.next({force: false})
      await dev.settle(2)
      expect(dev.logged).toHaveLength(1)
      expect(dev.logged[0]).toMatch(/^The device does not match .*\.env:/)
      expect(dev.logged[0]).toMatch(/: restart mikro dev$/)
      dev.sub.unsubscribe()
    })

    it('reports env events without a console, even right after a checking event', async () => {
      const dev = startDev({agent: true, envFile: pathlib.join(tempDir, '.env')})
      await dev.settle(1)
      expect(dev.envEvents).toEqual(['env_changed'])
      for (const n of [2, 3]) {
        dev.deploys$.next({force: false})
        await dev.settle(n)
      }
      expect(dev.envEvents).toEqual(['env_changed', 'env_diff'])
      dev.sub.unsubscribe()
    })

    it('writes .env on every deploy to the simulator', async () => {
      const dev = startDev({envPolicy: 'mirror'})
      await dev.settle(1)
      dev.deploys$.next({force: false})
      await dev.settle(2)
      const all = ['MIKRO_ENV', 'TOKEN', 'URL']
      expect(dev.written()).toEqual([all, all])
      expect(dev.deploys.map((d) => d.pruneEnv)).toEqual([true, true])
      dev.sub.unsubscribe()
    })

    it('does not deploy when a named file has no variables', async () => {
      const dev = startDev({envFile: pathlib.join(tempDir, 'empty.env')})
      writeFileSync(pathlib.join(tempDir, 'empty.env'), '')
      await dev.settle(1)
      expect(dev.deploys).toHaveLength(0)
      expect(dev.logged.at(-1)).toContain('No variables in')
      dev.sub.unsubscribe()
    })
  })
})
