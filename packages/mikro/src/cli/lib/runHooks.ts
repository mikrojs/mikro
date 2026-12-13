import {spawn} from 'node:child_process'
import {existsSync, readFileSync} from 'node:fs'
import * as pathlib from 'node:path'

import {concat, Observable} from 'rxjs'

import {UserError} from './errorMessage.ts'
import {assertNoLegacyMikroConfig} from './legacyConfig.ts'

/**
 * Read `mikro.predeploy` from the project's package.json. Returns an
 * empty array if the file, the `mikro` field, or the `predeploy` field
 * is missing. Throws on malformed `predeploy` values.
 */
export function getPredeployCommands(projectRoot: string): string[] {
  const path = pathlib.join(projectRoot, 'package.json')
  let raw: string
  try {
    raw = readFileSync(path, 'utf-8')
  } catch {
    return []
  }
  const pkg = JSON.parse(raw) as {mikro?: {predeploy?: unknown}; mikrojs?: unknown}
  assertNoLegacyMikroConfig(pkg, 'package.json')
  const value = pkg.mikro?.predeploy
  if (value === undefined || value === null) return []
  if (typeof value === 'string') return [value]
  if (Array.isArray(value) && value.every((v) => typeof v === 'string')) return value as string[]
  throw new UserError(
    'Invalid mikro.predeploy in package.json: expected string or array of strings',
  )
}

export type HookEvent =
  | {type: 'start'; command: string}
  | {type: 'stdout'; command: string; chunk: Uint8Array}
  | {type: 'stderr'; command: string; chunk: Uint8Array}
  | {type: 'complete'; command: string}

export class HookError extends UserError {
  readonly command: string
  readonly exitCode: number | null
  readonly signal: NodeJS.Signals | null

  constructor(command: string, exitCode: number | null, signal: NodeJS.Signals | null) {
    const detail = signal ? `signal ${signal}` : `exit ${exitCode}`
    super(`Hook failed: ${command} (${detail})`)
    this.command = command
    this.exitCode = exitCode
    this.signal = signal
  }
}

/** The workspace `root` is in: the nearest folder at or above it with a
 *  pnpm-workspace.yaml or a package.json that has `workspaces`. */
function workspaceRoot(root: string): string | undefined {
  for (let dir = root; ; dir = pathlib.dirname(dir)) {
    if (existsSync(pathlib.join(dir, 'pnpm-workspace.yaml'))) return dir
    try {
      const pkg = JSON.parse(readFileSync(pathlib.join(dir, 'package.json'), 'utf-8')) as {
        workspaces?: unknown
      }
      if (pkg.workspaces !== undefined) return dir
    } catch {
      // no package.json here, or not one to read
    }
    if (pathlib.dirname(dir) === dir) return undefined
  }
}

/** The PATH a package manager gives a hook: the project's node_modules/.bin,
 *  then the workspace root's. Also set when the shell helper started mikro. */
export function hookPath(root: string, pathVar: string | undefined): string {
  const bins = [pathlib.join(root, 'node_modules', '.bin')]
  const workspace = workspaceRoot(root)
  if (workspace !== undefined && workspace !== root) {
    bins.push(pathlib.join(workspace, 'node_modules', '.bin'))
  }
  return [...bins, ...(pathVar ? [pathVar] : [])].join(pathlib.delimiter)
}

function runHook(command: string, cwd: string): Observable<HookEvent> {
  return new Observable<HookEvent>((subscriber) => {
    const abort = new AbortController()
    // So `tsc`, `eslint`, etc. resolve without `npx` / `pnpm exec` in the command
    const env = {...process.env, PATH: hookPath(cwd, process.env.PATH)}

    subscriber.next({type: 'start', command})

    const child = spawn(command, {
      shell: true,
      cwd,
      env,
      signal: abort.signal,
      stdio: ['ignore', 'pipe', 'pipe'],
    })

    child.stdout?.on('data', (chunk: Uint8Array) => {
      subscriber.next({type: 'stdout', command, chunk})
    })
    child.stderr?.on('data', (chunk: Uint8Array) => {
      subscriber.next({type: 'stderr', command, chunk})
    })
    child.on('error', (err) => {
      if (abort.signal.aborted) return
      subscriber.error(err)
    })
    child.on('close', (code, signal) => {
      if (abort.signal.aborted) return
      if (code === 0) {
        subscriber.next({type: 'complete', command})
        subscriber.complete()
      } else {
        subscriber.error(new HookError(command, code, signal))
      }
    })

    return () => {
      abort.abort()
    }
  })
}

/**
 * Run `commands` sequentially, fail-fast. Unsubscribe cancels the in-flight
 * hook (via AbortController) and skips the rest.
 */
export function runHooks(commands: readonly string[], cwd: string): Observable<HookEvent> {
  return concat(...commands.map((cmd) => runHook(cmd, cwd)))
}
