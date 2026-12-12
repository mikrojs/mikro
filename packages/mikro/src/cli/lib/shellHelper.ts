/* eslint-disable no-console */
import {
  accessSync,
  chmodSync,
  constants,
  existsSync,
  mkdirSync,
  readFileSync,
  realpathSync,
  statSync,
  writeFileSync,
} from 'node:fs'
import {homedir} from 'node:os'
import * as pathlib from 'node:path'
import {styleText} from 'node:util'

import {bash, fish, zsh} from '@optique/core/completion'

import {isAgentMode} from './agent.ts'
import {mikroCommand, type PkgManager, pmFromUserAgent} from './pkgManager.ts'

/** Bump when the shim script changes, the shell setups in it included, so the
 *  CLI reports installed copies as out of date. A test fails until this is done. */
export const SHIM_VERSION = 1

const MARKER = '# mikro shim v'

const COMPLETION = {bash, fish, zsh}

export type ShellName = keyof typeof COMPLETION

/** The shell `mikro shell init` supports, from `$SHELL`. */
export function shellName(shell: string | undefined): ShellName | undefined {
  const name = pathlib.basename(shell ?? '')
  return Object.hasOwn(COMPLETION, name) ? (name as ShellName) : undefined
}

/** What `mikro shell init <shell>` prints for the shell to run at startup:
 *  `~/.local/bin` on the PATH, and completion. The completion script asks
 *  `mikro` for the candidates on every Tab, so through the shim it completes
 *  what the current project's mikro has. */
export function shellInit(shell: ShellName): string {
  const completion = COMPLETION[shell].generateScript('mikro', ['completion', shell]).trim()
  if (shell === 'fish') {
    return [
      'contains -- $HOME/.local/bin $PATH; or set -gx PATH $HOME/.local/bin $PATH',
      completion,
    ].join('\n')
  }
  return [
    'case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) export PATH="$HOME/.local/bin:$PATH" ;; esac',
    // zsh registers a completion only once its completion system is loaded
    ...(shell === 'zsh'
      ? ['(( $+functions[compdef] )) || { autoload -Uz compinit && compinit; }']
      : []),
    completion,
  ].join('\n')
}

const INIT_END = 'MIKRO_SHELL_INIT_END'

/** Runs the nearest project's own mikro. Outside a project it runs a globally
 *  installed one, else the commands that need no project through npx. The one
 *  command it answers itself is `mikro shell init`, since a shell starts
 *  outside a project. */
export function shimScript(): string {
  const inits = (Object.keys(COMPLETION) as ShellName[]).map(
    (shell) => `3:${shell}) cat <<'${INIT_END}'\n${shellInit(shell)}\n${INIT_END}\n;;`,
  )
  return `#!/bin/sh
${MARKER}${SHIM_VERSION}: runs the current project's mikro.
# Written by \`mikro shell install\`. To remove it, delete this file.
if [ "$1" != shell ] || [ "$2" != init ]; then
  export MIKRO_SHIM=${SHIM_VERSION}
  dir=$PWD
  while :; do
    if [ -f "$dir/node_modules/.bin/mikro" ] && [ -x "$dir/node_modules/.bin/mikro" ]; then
      exec "$dir/node_modules/.bin/mikro" "$@"
    fi
    next=$(dirname "$dir")
    [ "$next" = "$dir" ] && break
    dir=$next
  done
  # Outside a project: a globally installed mikro, if there is one
  set -f
  IFS=:
  for dir in $PATH; do
    [ -n "$dir" ] && [ -f "$dir/mikro" ] && [ -x "$dir/mikro" ] || continue
    case $(sed -n 2p "$dir/mikro" 2>/dev/null) in "${MARKER}"*) continue ;; esac
    exec "$dir/mikro" "$@"
  done
  unset IFS
  bold= dim= reset=
  if [ -t 2 ] && [ -z "$NO_COLOR" ]; then
    bold=$(printf '\\033[1m')
    dim=$(printf '\\033[2m')
    reset=$(printf '\\033[0m')
  fi
  # The commands that need no project run the latest mikro through npx
  case "$1" in
  ls | console | name | env | erase | clean | flash | docs | home | help | version | --help | --version)
    if command -v npx >/dev/null 2>&1; then
      # npx may ask to download mikro: say why, but only to a person
      [ -t 2 ] && printf '%s%s%s%s\\n' "$dim" "No Mikro.js project found in the current directory. Running " "$reset" "npx mikro $*" >&2
      # npx asks on stdout, where a pipe hides the question
      yes=
      [ -t 1 ] || yes=--yes
      exec npx $yes mikro "$@"
    fi
    echo "Outside a Mikro.js project, mikro $1 runs through npx, and npx was not found." >&2
    echo "npx comes with npm. A globally installed mikro works too." >&2
    exit 1
    ;;
  esac
  echo "mikro\${1:+ $1} only works inside a Mikro.js project. No project found in the current directory or any parent directory." >&2
  echo "In a project, install the dependencies first. To create a project:" >&2
  printf '    %s%s%s\\n' "$bold" "npm create mikro" "$reset" >&2
  exit 1
fi
# The setups \`mikro shell init <shell>\` prints. sh parses this part on no other run.
case "$#:$3" in
${inits.join('\n')}
*) echo "Usage: mikro shell init bash|zsh|fish" >&2; exit 1 ;;
esac
`
}

export function shimPath(home: string = homedir()): string {
  return pathlib.join(home, '.local', 'bin', 'mikro')
}

/** The version of the shim at `path`: 'none' when nothing is there, 'foreign'
 *  when it is something else, a folder or an unreadable file included. */
export function shimVersion(path: string = shimPath()): number | 'none' | 'foreign' {
  let content: string
  try {
    content = readFileSync(path, 'utf8')
  } catch (err) {
    return (err as NodeJS.ErrnoException).code === 'ENOENT' ? 'none' : 'foreign'
  }
  const line = content.split('\n').find((l) => l.startsWith(MARKER))
  const version = line === undefined ? NaN : parseInt(line.slice(MARKER.length), 10)
  return Number.isNaN(version) ? 'foreign' : version
}

export type ShimInstall =
  | {path: string; status: 'installed' | 'current' | 'foreign'}
  | {path: string; status: 'updated'; from: number}

/** Write the shim to `~/.local/bin/mikro`, over an older shim but never over
 *  a file that is something else (status 'foreign'). */
export function installShim(home: string = homedir()): ShimInstall {
  const path = shimPath(home)
  const installed = shimVersion(path)
  if (installed === 'foreign') return {path, status: 'foreign'}
  if (installed === SHIM_VERSION) return {path, status: 'current'}
  mkdirSync(pathlib.dirname(path), {recursive: true})
  writeFileSync(path, shimScript())
  // not writeFileSync's mode: that applies to a new file only
  chmodSync(path, 0o755)
  return installed === 'none'
    ? {path, status: 'installed'}
    : {path, status: 'updated', from: installed}
}

/** Where the state of the tip about the shim is kept. */
function offerFile(home: string, env: NodeJS.ProcessEnv): string {
  const config = env.XDG_CONFIG_HOME || pathlib.join(home, '.config')
  return pathlib.join(config, 'mikro', 'shell.json')
}

function readOffer(home: string, env: NodeJS.ProcessEnv): Record<string, unknown> {
  try {
    const state: unknown = JSON.parse(readFileSync(offerFile(home, env), 'utf8'))
    return typeof state === 'object' && state !== null ? (state as Record<string, unknown>) : {}
  } catch {
    return {}
  }
}

function writeOffer(home: string, env: NodeJS.ProcessEnv, state: object): void {
  const file = offerFile(home, env)
  mkdirSync(pathlib.dirname(file), {recursive: true})
  writeFileSync(file, `${JSON.stringify(state)}\n`)
}

/** Whether to offer the shim: none is installed and the tip about it was not
 *  dismissed. */
export function shouldOfferShim(
  home: string = homedir(),
  env: NodeJS.ProcessEnv = process.env,
): boolean {
  return shimVersion(shimPath(home)) === 'none' && readOffer(home, env).offer !== 'never'
}

const TIP_AGAIN_MS = 24 * 60 * 60 * 1000
const TIP_AGAIN_RUNS = 10

/** Counts a run of mikro without the shim and says whether the tip about the
 *  shim is due: on the first run, then a day or ten runs after the last tip,
 *  whichever comes first. Never due when the count cannot be saved. */
export function shimTipDue(
  home: string = homedir(),
  env: NodeJS.ProcessEnv = process.env,
  now: number = Date.now(),
): boolean {
  const {offer, shown, runs} = readOffer(home, env)
  if (offer === 'never') return false
  const due =
    typeof shown !== 'number' ||
    typeof runs !== 'number' ||
    now - shown > TIP_AGAIN_MS ||
    runs + 1 >= TIP_AGAIN_RUNS
  try {
    writeOffer(home, env, due ? {shown: now, runs: 0} : {shown, runs: runs + 1})
  } catch {
    return false
  }
  return due
}

/** Turns the tip about the shim off for good. */
export function dismissShimTip(
  home: string = homedir(),
  env: NodeJS.ProcessEnv = process.env,
): void {
  writeOffer(home, env, {offer: 'never'})
}

function pathEntries(pathVar: string | undefined): string[] {
  return (pathVar ?? '').split(pathlib.delimiter).filter((entry) => entry !== '')
}

export function isOnPath(dir: string, pathVar: string | undefined): boolean {
  return pathEntries(pathVar).some((entry) => pathlib.resolve(entry) === pathlib.resolve(dir))
}

/** The `mikro` a shell finds first. Skips `node_modules/.bin` entries: package
 *  managers put those in front for the commands they run, shells do not. */
export function firstMikroOnPath(pathVar: string | undefined): string | undefined {
  for (const entry of pathEntries(pathVar)) {
    if (pathlib.resolve(entry).endsWith(pathlib.join('node_modules', '.bin'))) continue
    const candidate = pathlib.join(entry, 'mikro')
    try {
      accessSync(candidate, constants.X_OK)
      if (statSync(candidate).isFile()) return realpathSync(candidate)
    } catch {
      // not in this entry
    }
  }
  return undefined
}

/** The startup file to put the `mikro shell init` line in, and that line. Off
 *  the PATH the line names the shim by its path, so it runs before the PATH is set. */
function startup(
  shell: ShellName,
  home: string,
  env: NodeJS.ProcessEnv,
  platform: NodeJS.Platform,
): {file: string; line: string} {
  const onPath = isOnPath(pathlib.dirname(shimPath(home)), env.PATH)
  const init = `${onPath ? '' : '~/.local/bin/'}mikro shell init ${shell}`
  if (shell === 'fish') {
    const config = env.XDG_CONFIG_HOME || pathlib.join(home, '.config')
    return {file: pathlib.join(config, 'fish', 'config.fish'), line: `${init} | source`}
  }
  const file =
    shell === 'zsh'
      ? pathlib.join(env.ZDOTDIR || home, '.zshrc')
      : pathlib.join(home, platform === 'darwin' ? '.bash_profile' : '.bashrc')
  return {file, line: `eval "$(${init})"`}
}

/** How to get the line into the startup file, undefined once it is there or
 *  for a shell `mikro shell init` does not support. Reads that one file, so a
 *  line in a file that it loads is not seen. */
function initStep(
  home: string,
  env: NodeJS.ProcessEnv,
  platform: NodeJS.Platform,
): string | undefined {
  const shell = shellName(env.SHELL)
  if (shell === undefined) return undefined
  const {file, line} = startup(shell, home, env, platform)
  try {
    const lines = readFileSync(file, 'utf8').split('\n')
    if (lines.some((l) => l.includes('mikro shell init') && !l.trimStart().startsWith('#'))) {
      return undefined
    }
  } catch {
    // no startup file yet
  }
  const shown = file.startsWith(home + pathlib.sep) ? `~${file.slice(home.length)}` : file
  return `add this line to the end of ${shown}, then open a new terminal:\n    ${line}`
}

/** What keeps the shim at `path` from running when the user types `mikro`,
 *  with what to do about it. Undefined when it runs. */
export function shimProblem(
  path: string = shimPath(),
  env: NodeJS.ProcessEnv = process.env,
  platform: NodeJS.Platform = process.platform,
  home: string = homedir(),
): string | undefined {
  if (!isOnPath(pathlib.dirname(path), env.PATH)) {
    if (shellName(env.SHELL) === undefined) {
      return [
        "~/.local/bin is not on the PATH. Add this line to the shell's startup file, then open a new terminal:",
        '    export PATH="$HOME/.local/bin:$PATH"',
      ].join('\n')
    }
    const step = initStep(home, env, platform)
    return step === undefined
      ? '~/.local/bin is not on the PATH of this terminal. Open a new terminal.'
      : `~/.local/bin is not on the PATH. To put it there and turn on completion, ${step}`
  }
  const first = firstMikroOnPath(env.PATH)
  if (first !== undefined && first !== realpathSync(path)) {
    return [
      `Another mikro comes first on the PATH: ${first}`,
      'It runs in place of ~/.local/bin/mikro. Put ~/.local/bin before it on the PATH, or remove it.',
    ].join('\n')
  }
  return undefined
}

/** How to turn on completion when typing `mikro` already runs the shim.
 *  Undefined when it is on, and while shimProblem has something to say: off
 *  the PATH it gives the line itself, and behind another mikro the line would
 *  run that one at every shell start. */
export function completionHint(
  env: NodeJS.ProcessEnv = process.env,
  platform: NodeJS.Platform = process.platform,
  home: string = homedir(),
): string | undefined {
  if (shimProblem(shimPath(home), env, platform, home) !== undefined) return undefined
  const step = initStep(home, env, platform)
  return step === undefined ? undefined : `To turn on completion, ${step}`
}

/** One line when the command ran through a shim older than the one this CLI
 *  ships. The shim sets MIKRO_SHIM, so a run through `npx` says nothing. */
export function noticeOutdatedShim(env: NodeJS.ProcessEnv = process.env): void {
  const version = env.MIKRO_SHIM
  if (version === undefined || !/^\d+$/.test(version) || Number(version) >= SHIM_VERSION) return
  console.error(
    'The `mikro` command in ~/.local/bin is out of date. Update it with `mikro shell install`.',
  )
}

/** Whether `dir` is in a project with its own mikro, where the shim finds one. */
function inProject(dir: string): boolean {
  for (;;) {
    if (existsSync(pathlib.join(dir, 'node_modules', '.bin', 'mikro'))) return true
    const parent = pathlib.dirname(dir)
    if (parent === dir) return false
    dir = parent
  }
}

/** Whether this run is one to tip about the shim on: a project's mikro, started
 *  through a package manager for want of a `mikro` command to type, and the
 *  offer still open. */
export function shimOfferApplies(
  env: NodeJS.ProcessEnv = process.env,
  argv: string[] = process.argv,
  cwd: string = process.cwd(),
  home: string = homedir(),
): boolean {
  return (
    env.MIKRO_SHIM === undefined &&
    // typed as `mikro`, with the project's .bin on the PATH: nothing to tip about
    pmFromUserAgent(env) !== undefined &&
    env.CI === undefined &&
    !argv.includes('--json') &&
    // a global install is a `mikro` command already
    firstMikroOnPath(env.PATH) === undefined &&
    inProject(cwd) &&
    shouldOfferShim(home, env)
  )
}

/** The tip about the shim, in a box like the update notice so it reads apart
 *  from the command's output. Plain lines when the terminal is too narrow. */
export function shimTip(pm: PkgManager, columns: number = process.stderr.columns ?? 80): string {
  const install = mikroCommand(pm, 'shell install')
  const dismiss = mikroCommand(pm, 'shell dismiss')
  const hide = `(Run ${dismiss} to never see this tip again.)`
  const lines = [
    'Tip: install the shell helper to run `mikro <command>`',
    `in any project, without going through \`${mikroCommand(pm, '').split(' ')[0]}\`:`,
    '',
    `    ${install}`,
    '',
    hide,
  ]
  const style = (format: 'cyan' | 'dim' | 'yellow', text: string) =>
    styleText(format, text, {stream: process.stderr})
  // styled after the padding, so the padding counts what is shown
  const styled = (line: string) =>
    line
      .replace(install, style('cyan', install))
      .replace(
        hide,
        `${style('dim', '(Run ')}${dismiss}${style('dim', ' to never see this tip again.)')}`,
      )
  const width = Math.max(...lines.map((line) => line.length))
  if (columns < width + 12) return ['', ...lines.map(styled), ''].join('\n')
  const side = style('yellow', '│')
  const row = (line: string) => `   ${side}   ${styled(line.padEnd(width))}   ${side}`
  return [
    '',
    `   ${style('yellow', `╭${'─'.repeat(width + 6)}╮`)}`,
    row(''),
    ...lines.map(row),
    row(''),
    `   ${style('yellow', `╰${'─'.repeat(width + 6)}╯`)}`,
    '',
  ].join('\n')
}

/** Shows the tip to a person at a terminal, before the command they ran: now
 *  and then (`shimTipDue`), until the shim is there or the tip is dismissed. */
export function tipShim(): void {
  // The tip names what the person just typed, which may not be the project's pm
  const pm = pmFromUserAgent()
  if (pm === undefined || !process.stderr.isTTY || isAgentMode()) return
  if (shimOfferApplies() && shimTipDue()) console.error(shimTip(pm))
}
