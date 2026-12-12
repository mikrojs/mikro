import {existsSync, readFileSync, realpathSync} from 'node:fs'
import * as pathlib from 'node:path'

import globalDirectory from 'global-directory'

function isInside(path: string, dir: string): boolean {
  let real: string
  try {
    real = realpathSync(dir)
  } catch {
    return false
  }
  const relative = pathlib.relative(real, path)
  return relative !== '' && !relative.startsWith('..') && !pathlib.isAbsolute(relative)
}

const UPDATE_COMMANDS = {
  npm: 'npm install -g mikro',
  yarn: 'yarn global add mikro',
  pnpm: 'pnpm add -g mikro',
  bun: 'bun add -g mikro',
}

/** The package manager that installed the mikro in `root` globally, undefined
 *  for an install that is not global. pnpm and bun have no lookup for their
 *  global folder, so those go by its fixed part. */
function globalManager(
  root: string,
  dirs: {npm: string; yarn: string} = {
    npm: globalDirectory.npm.packages,
    yarn: globalDirectory.yarn.packages,
  },
): keyof typeof UPDATE_COMMANDS | undefined {
  const real = realpathSync(root)
  if (isInside(real, dirs.npm)) return 'npm'
  if (isInside(real, dirs.yarn)) return 'yarn'
  if (/[/\\]pnpm[/\\]global[/\\]/.test(real)) return 'pnpm'
  if (/[/\\]install[/\\]global[/\\]node_modules[/\\]/.test(real)) return 'bun'
  return undefined
}

/** The command that updates a globally installed mikro in `root`, undefined
 *  for an install that is not global. */
export function globalUpdateCommand(
  root: string,
  dirs?: {npm: string; yarn: string},
): string | undefined {
  const manager = globalManager(root, dirs)
  return manager && UPDATE_COMMANDS[manager]
}

/** The script a mikro package in `dir` runs as `mikro`, undefined when there
 *  is no such package. */
function mikroBin(dir: string): string | undefined {
  const manifest = pathlib.join(dir, 'package.json')
  if (!existsSync(manifest)) return undefined
  let bin: unknown
  try {
    bin = (JSON.parse(readFileSync(manifest, 'utf8')) as {bin?: unknown}).bin
  } catch {
    return undefined
  }
  const script = typeof bin === 'string' ? bin : (bin as {mikro?: unknown} | undefined)?.mikro
  if (typeof script !== 'string') return undefined
  const path = pathlib.join(realpathSync(dir), script)
  return existsSync(path) ? path : undefined
}

/** For a globally installed mikro in `root`: the `mikro` script of the project
 *  that `cwd` is in, to run in its place. A global install goes out of date and
 *  fails in projects that need a newer version. Undefined outside a project,
 *  and for an install that is not global, so `npx mikro@<version>` runs as asked. */
export function projectMikro(
  root: string,
  cwd: string = process.cwd(),
  dirs?: {npm: string; yarn: string},
): string | undefined {
  if (globalManager(root, dirs) === undefined) return undefined
  const own = realpathSync(root)
  for (let dir = cwd; ; dir = pathlib.dirname(dir)) {
    const candidate = pathlib.join(dir, 'node_modules', 'mikro')
    const bin = mikroBin(candidate)
    if (bin !== undefined && realpathSync(candidate) !== own) return bin
    if (pathlib.dirname(dir) === dir) return undefined
  }
}
