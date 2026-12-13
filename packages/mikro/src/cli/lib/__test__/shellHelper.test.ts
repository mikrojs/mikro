import {execFileSync, spawnSync} from 'node:child_process'
import {createHash} from 'node:crypto'
import {
  chmodSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readFileSync,
  realpathSync,
  rmSync,
  statSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import {firstMikroOnPath} from '../pkgManager.ts'
import {
  completionHint,
  dismissShimTip,
  installShim,
  isOnPath,
  noticeOutdatedShim,
  shellInit,
  shellName,
  SHIM_VERSION,
  shimOfferApplies,
  shimPath,
  shimProblem,
  shimScript,
  shimTip,
  shimTipDue,
  shimVersion,
  shouldOfferShim,
} from '../shellHelper.ts'

let dir: string

beforeEach(() => {
  dir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'mikro-shim-')))
})

afterEach(() => {
  rmSync(dir, {recursive: true, force: true})
})

function writeExecutable(path: string, content: string) {
  mkdirSync(pathlib.dirname(path), {recursive: true})
  writeFileSync(path, content)
  chmodSync(path, 0o755)
}

describe('installShim', () => {
  it('writes an executable script to ~/.local/bin/mikro', () => {
    expect(installShim(dir)).toEqual({path: shimPath(dir), status: 'installed'})
    expect(shimPath(dir)).toBe(pathlib.join(dir, '.local', 'bin', 'mikro'))
    expect(readFileSync(shimPath(dir), 'utf8')).toBe(shimScript())
    expect(statSync(shimPath(dir)).mode & 0o111).toBe(0o111)
  })

  it('leaves a current shim alone', () => {
    installShim(dir)
    expect(installShim(dir).status).toBe('current')
  })

  it('replaces an older shim', () => {
    writeExecutable(shimPath(dir), '#!/bin/sh\n# mikro shim v0: old\n')
    expect(installShim(dir)).toEqual({path: shimPath(dir), status: 'updated', from: 0})
    expect(readFileSync(shimPath(dir), 'utf8')).toBe(shimScript())
  })

  it('makes an older shim executable again', () => {
    writeExecutable(shimPath(dir), '#!/bin/sh\n# mikro shim v0: old\n')
    chmodSync(shimPath(dir), 0o644)
    installShim(dir)
    expect(statSync(shimPath(dir)).mode & 0o111).toBe(0o111)
  })

  it('leaves a folder at the path as it is', () => {
    mkdirSync(shimPath(dir), {recursive: true})
    expect(installShim(dir)).toEqual({path: shimPath(dir), status: 'foreign'})
    expect(statSync(shimPath(dir)).isDirectory()).toBe(true)
  })

  it('leaves a file that is not a shim as it is', () => {
    writeExecutable(shimPath(dir), '#!/bin/sh\necho other\n')
    expect(installShim(dir)).toEqual({path: shimPath(dir), status: 'foreign'})
    expect(readFileSync(shimPath(dir), 'utf8')).toBe('#!/bin/sh\necho other\n')
  })

  it('reads the version of an installed shim', () => {
    expect(shimVersion(shimPath(dir))).toBe('none')
    installShim(dir)
    expect(shimVersion(shimPath(dir))).toBe(SHIM_VERSION)
  })
})

describe('the offer of the shim', () => {
  const DAY = 24 * 60 * 60 * 1000

  it('is open until a shim is there', () => {
    expect(shouldOfferShim(dir, {})).toBe(true)
    installShim(dir)
    expect(shouldOfferShim(dir, {})).toBe(false)
  })

  it('is closed when another file has the place of the shim', () => {
    writeExecutable(shimPath(dir), '#!/bin/sh\necho other\n')
    expect(shouldOfferShim(dir, {})).toBe(false)
  })

  it('is closed once the tip is dismissed', () => {
    dismissShimTip(dir, {})
    expect(shouldOfferShim(dir, {})).toBe(false)
  })

  it('keeps the answer in XDG_CONFIG_HOME when that is set', () => {
    const env = {XDG_CONFIG_HOME: pathlib.join(dir, 'xdg')}
    dismissShimTip(dir, env)
    expect(
      JSON.parse(readFileSync(pathlib.join(dir, 'xdg', 'mikro', 'shell.json'), 'utf8')),
    ).toEqual({offer: 'never'})
    expect(shouldOfferShim(dir, env)).toBe(false)
    expect(shouldOfferShim(dir, {})).toBe(true)
  })

  it('is open when the answer file is unreadable', () => {
    mkdirSync(pathlib.join(dir, '.config', 'mikro'), {recursive: true})
    writeFileSync(pathlib.join(dir, '.config', 'mikro', 'shell.json'), 'not json')
    expect(shouldOfferShim(dir, {})).toBe(true)
  })

  describe('the tip', () => {
    it('is due on the first run, then on every tenth', () => {
      const due = Array.from({length: 21}, () => shimTipDue(dir, {}, 1000))
      expect(due.flatMap((yes, run) => (yes ? [run + 1] : []))).toEqual([1, 11, 21])
    })

    it('is due a day after the last tip, however few the runs', () => {
      expect(shimTipDue(dir, {}, 1000)).toBe(true)
      expect(shimTipDue(dir, {}, 1000 + 0.9 * DAY)).toBe(false)
      expect(shimTipDue(dir, {}, 1000 + 1.1 * DAY)).toBe(true)
      expect(shimTipDue(dir, {}, 1000 + 1.2 * DAY)).toBe(false)
    })

    it('is never due once dismissed, and leaves that answer alone', () => {
      dismissShimTip(dir, {})
      expect(shimTipDue(dir, {}, 400 * DAY)).toBe(false)
      expect(shouldOfferShim(dir, {})).toBe(false)
    })

    it('is due when the answer file is unreadable', () => {
      mkdirSync(pathlib.join(dir, '.config', 'mikro'), {recursive: true})
      writeFileSync(pathlib.join(dir, '.config', 'mikro', 'shell.json'), 'not json')
      expect(shimTipDue(dir, {}, 1000)).toBe(true)
    })

    it('is not due when the count cannot be saved', () => {
      writeFileSync(pathlib.join(dir, '.config'), 'a file where the folder goes')
      expect(shimTipDue(dir, {}, 1000)).toBe(false)
    })
  })
})

describe('the shim script', () => {
  it("runs the nearest project's mikro with the arguments it was given", () => {
    installShim(dir)
    const project = pathlib.join(dir, 'project')
    writeExecutable(
      pathlib.join(project, 'node_modules', '.bin', 'mikro'),
      '#!/bin/sh\necho "shim=$MIKRO_SHIM"\nfor arg in "$@"; do echo "arg=$arg"; done\n',
    )
    const nested = pathlib.join(project, 'app', 'lib')
    mkdirSync(nested, {recursive: true})
    const out = execFileSync(shimPath(dir), ['dev', '--port', 'a b'], {cwd: nested})
    expect(out.toString()).toBe(`shim=${SHIM_VERSION}\narg=dev\narg=--port\narg=a b\n`)
  })

  // dirname and sed, and no mikro
  const system = '/usr/bin:/bin'

  it('fails outside a project when no mikro is installed globally', () => {
    installShim(dir)
    // its own folder on the PATH: it must not run itself
    const env = {PATH: `${pathlib.dirname(shimPath(dir))}:${system}`}
    for (const cwd of [dir, '/']) {
      const result = spawnSync(shimPath(dir), ['dev'], {cwd, env, timeout: 10_000})
      expect(result.status).toBe(1)
      expect(result.stderr.toString()).toContain('only works inside a Mikro.js project')
    }
  })

  /** A PATH with dirname and sed and nothing else: no npx and no mikro. */
  function toolsOnly(): string {
    const tools = pathlib.join(dir, 'tools')
    mkdirSync(tools)
    for (const tool of ['dirname', 'sed']) {
      const found = ['/usr/bin', '/bin']
        .map((bin) => pathlib.join(bin, tool))
        .find((path) => existsSync(path))
      symlinkSync(found!, pathlib.join(tools, tool))
    }
    return tools
  }

  it('runs a command that needs no project through npx', () => {
    installShim(dir)
    const tools = toolsOnly()
    writeExecutable(pathlib.join(tools, 'npx'), '#!/bin/sh\necho "npx: $* shim=$MIKRO_SHIM"\n')
    const run = (...args: string[]) =>
      spawnSync(shimPath(dir), args, {cwd: dir, env: {PATH: tools}, timeout: 10_000})
    const listed = run('ls', '--json')
    // --yes, since npx asks on stdout and here that is a pipe
    expect(listed.stdout.toString()).toBe(`npx: --yes mikro ls --json shim=${SHIM_VERSION}\n`)
    // the line that says why is for a terminal only
    expect(listed.stderr.toString()).toBe('')
    expect(run('--help').stdout.toString()).toContain('npx: --yes mikro --help ')
    for (const args of [['dev'], ['deploy', 'ls'], []]) {
      const result = run(...args)
      expect(result.status).toBe(1)
      expect(result.stdout.toString()).toBe('')
      const named = ['mikro', ...args.slice(0, 1)].join(' ')
      expect(result.stderr.toString()).toContain(`${named} only works inside a Mikro.js project.`)
    }
  })

  it('skips an empty entry of the PATH', () => {
    installShim(dir)
    const env = {PATH: `:${toolsOnly()}:`}
    const result = spawnSync(shimPath(dir), ['dev'], {cwd: dir, env, timeout: 10_000})
    expect(result.status).toBe(1)
    expect(result.stderr.toString()).toContain('mikro dev only works inside a Mikro.js project.')
  })

  it('fails for such a command when there is no npx', () => {
    installShim(dir)
    const env = {PATH: toolsOnly()}
    const result = spawnSync(shimPath(dir), ['ls'], {cwd: dir, env, timeout: 10_000})
    expect(result.status).toBe(1)
    expect(result.stderr.toString()).toContain('mikro ls runs through npx, and npx was not found.')
    expect(result.stderr.toString()).not.toContain('only works inside')
  })

  it('runs a globally installed mikro outside a project', () => {
    installShim(dir)
    const global = pathlib.join(dir, 'global', 'bin')
    writeExecutable(
      pathlib.join(global, 'mikro'),
      '#!/bin/sh\necho "global: $* shim=$MIKRO_SHIM"\n',
    )
    const env = {PATH: `${pathlib.dirname(shimPath(dir))}:${global}:${system}`}
    const out = execFileSync(shimPath(dir), ['ls', 'a b'], {cwd: dir, env})
    expect(out.toString()).toBe(`global: ls a b shim=${SHIM_VERSION}\n`)
  })

  it("runs the project's mikro, not a global one, inside a project", () => {
    installShim(dir)
    const global = pathlib.join(dir, 'global', 'bin')
    writeExecutable(pathlib.join(global, 'mikro'), '#!/bin/sh\necho global\n')
    const project = pathlib.join(dir, 'project')
    writeExecutable(
      pathlib.join(project, 'node_modules', '.bin', 'mikro'),
      '#!/bin/sh\necho project\n',
    )
    const env = {PATH: `${global}:${system}`}
    expect(execFileSync(shimPath(dir), ['ls'], {cwd: project, env}).toString()).toBe('project\n')
  })
})

describe('PATH checks', () => {
  it('finds a folder on the PATH, with or without a trailing slash', () => {
    expect(isOnPath('/home/u/.local/bin', '/usr/bin:/home/u/.local/bin/')).toBe(true)
    expect(isOnPath('/home/u/.local/bin', '/usr/bin:/bin')).toBe(false)
    expect(isOnPath('/home/u/.local/bin', undefined)).toBe(false)
  })

  it('finds the first mikro a shell would run, not the one a package manager put in front', () => {
    const local = pathlib.join(dir, 'project', 'node_modules', '.bin')
    const global = pathlib.join(dir, 'global', 'bin')
    writeExecutable(pathlib.join(local, 'mikro'), '#!/bin/sh\n')
    writeExecutable(pathlib.join(global, 'mikro'), '#!/bin/sh\n')
    installShim(dir)
    const shimDir = pathlib.dirname(shimPath(dir))
    expect(firstMikroOnPath([local, global, shimDir].join(':'))).toBe(pathlib.join(global, 'mikro'))
    expect(firstMikroOnPath([local, shimDir, global].join(':'))).toBe(shimPath(dir))
    expect(firstMikroOnPath(local)).toBeUndefined()
  })

  it('does not take a folder named mikro for the command', () => {
    mkdirSync(pathlib.join(dir, 'bin', 'mikro'), {recursive: true})
    expect(firstMikroOnPath(pathlib.join(dir, 'bin'))).toBeUndefined()
  })
})

describe('shimProblem', () => {
  it('is undefined when the shim is the first mikro on the PATH', () => {
    const {path} = installShim(dir)
    const env = {PATH: `${pathlib.dirname(path)}:/usr/bin`}
    expect(shimProblem(path, env, 'linux', dir)).toBeUndefined()
  })

  it('gives the line that puts ~/.local/bin on the PATH', () => {
    const {path} = installShim(dir)
    expect(shimProblem(path, {PATH: '/usr/bin', SHELL: '/bin/zsh'}, 'darwin', dir)).toBe(
      '~/.local/bin is not on the PATH. To put it there and turn on completion, ' +
        'add this line to the end of ~/.zshrc, then open a new terminal:\n' +
        '    eval "$(~/.local/bin/mikro shell init zsh)"',
    )
  })

  it('asks for a new terminal once the line is in the startup file', () => {
    const {path} = installShim(dir)
    writeFileSync(pathlib.join(dir, '.zshrc'), 'eval "$(~/.local/bin/mikro shell init zsh)"\n')
    expect(shimProblem(path, {PATH: '/usr/bin', SHELL: '/bin/zsh'}, 'darwin', dir)).toBe(
      '~/.local/bin is not on the PATH of this terminal. Open a new terminal.',
    )
  })

  it('gives the plain PATH line for a shell it has no setup for', () => {
    const {path} = installShim(dir)
    const problem = shimProblem(path, {PATH: '/usr/bin', SHELL: '/bin/ksh'}, 'linux', dir)
    expect(problem).toContain("the shell's startup file")
    expect(problem).toContain('export PATH="$HOME/.local/bin:$PATH"')
  })

  it('names another mikro that comes first', () => {
    const {path} = installShim(dir)
    const other = pathlib.join(dir, 'global', 'bin', 'mikro')
    writeExecutable(other, '#!/bin/sh\n')
    const env = {PATH: `${pathlib.dirname(other)}:${pathlib.dirname(path)}`}
    expect(shimProblem(path, env, 'linux', dir)).toContain(`comes first on the PATH: ${other}`)
  })
})

describe('completionHint', () => {
  const onPath = (shell: string) => ({
    PATH: pathlib.join(dir, '.local', 'bin'),
    SHELL: shell,
  })

  it('gives the line for the startup file of the shell', () => {
    expect(completionHint(onPath('/bin/zsh'), 'darwin', dir)).toBe(
      'To turn on completion, add this line to the end of ~/.zshrc, then open a new terminal:\n' +
        '    eval "$(mikro shell init zsh)"',
    )
    expect(completionHint(onPath('/bin/bash'), 'darwin', dir)).toContain('~/.bash_profile')
    expect(completionHint(onPath('/bin/bash'), 'linux', dir)).toContain('~/.bashrc')
    expect(completionHint(onPath('/usr/bin/fish'), 'linux', dir)).toContain(
      '~/.config/fish/config.fish, then open a new terminal:\n' +
        '    mikro shell init fish | source',
    )
  })

  it('looks where ZDOTDIR and XDG_CONFIG_HOME put the startup file', () => {
    const zdotdir = pathlib.join(dir, 'z')
    mkdirSync(zdotdir)
    writeFileSync(pathlib.join(zdotdir, '.zshrc'), 'eval "$(mikro shell init zsh)"\n')
    expect(completionHint({...onPath('/bin/zsh'), ZDOTDIR: zdotdir}, 'darwin', dir)).toBeUndefined()
    expect(
      completionHint({...onPath('/usr/bin/fish'), XDG_CONFIG_HOME: '/xdg'}, 'linux', dir),
    ).toContain('/xdg/fish/config.fish')
  })

  it('takes an empty ZDOTDIR or XDG_CONFIG_HOME as not set', () => {
    expect(completionHint({...onPath('/bin/zsh'), ZDOTDIR: ''}, 'darwin', dir)).toContain(
      'end of ~/.zshrc,',
    )
    expect(
      completionHint({...onPath('/usr/bin/fish'), XDG_CONFIG_HOME: ''}, 'linux', dir),
    ).toContain('end of ~/.config/fish/config.fish,')
  })

  it('does not take a commented-out line for the line', () => {
    writeFileSync(pathlib.join(dir, '.zshrc'), '  # eval "$(mikro shell init zsh)"\n')
    expect(completionHint(onPath('/bin/zsh'), 'darwin', dir)).toContain('eval "$(mikro shell init')
  })

  it('says nothing while another mikro would answer the line', () => {
    const {path} = installShim(dir)
    const other = pathlib.join(dir, 'global', 'bin', 'mikro')
    writeExecutable(other, '#!/bin/sh\n')
    const env = {PATH: `${pathlib.dirname(other)}:${pathlib.dirname(path)}`, SHELL: '/bin/zsh'}
    expect(completionHint(env, 'darwin', dir)).toBeUndefined()
  })

  it('says nothing once the line is there, for an unknown shell, or off the PATH', () => {
    expect(completionHint(onPath('/bin/ksh'), 'linux', dir)).toBeUndefined()
    expect(completionHint({PATH: '/usr/bin', SHELL: '/bin/zsh'}, 'darwin', dir)).toBeUndefined()
    writeFileSync(pathlib.join(dir, '.zshrc'), 'eval "$(~/.local/bin/mikro shell init zsh)"\n')
    expect(completionHint(onPath('/bin/zsh'), 'darwin', dir)).toBeUndefined()
  })
})

describe('mikro shell init', () => {
  it('takes the shell from $SHELL', () => {
    expect(shellName('/bin/zsh')).toBe('zsh')
    expect(shellName('/opt/homebrew/bin/fish')).toBe('fish')
    expect(shellName('/bin/sh')).toBeUndefined()
    expect(shellName('toString')).toBeUndefined()
    expect(shellName(undefined)).toBeUndefined()
  })

  it('is answered by the shim outside a project, with what the CLI prints', () => {
    installShim(dir)
    for (const shell of ['bash', 'zsh', 'fish'] as const) {
      const out = execFileSync(shimPath(dir), ['shell', 'init', shell], {cwd: dir})
      expect(out.toString()).toBe(`${shellInit(shell)}\n`)
    }
  })

  it('fails for a shell it has no setup for, no shell, or more arguments', () => {
    installShim(dir)
    for (const args of [['ksh'], [], ['zsh', 'extra']]) {
      const result = spawnSync(shimPath(dir), ['shell', 'init', ...args], {cwd: dir})
      expect(result.status).toBe(1)
      expect(result.stdout.toString()).toBe('')
      expect(result.stderr.toString()).toContain('Usage: mikro shell init bash|zsh|fish')
    }
  })

  it("leaves other `shell` commands to the project's mikro", () => {
    installShim(dir)
    writeExecutable(
      pathlib.join(dir, 'node_modules', '.bin', 'mikro'),
      '#!/bin/sh\necho "project: $*"\n',
    )
    const out = execFileSync(shimPath(dir), ['shell', 'install'], {cwd: dir})
    expect(out.toString()).toBe('project: shell install\n')
  })

  it('puts ~/.local/bin on the PATH and registers completion in bash', () => {
    installShim(dir)
    const out = execFileSync(
      'bash',
      [
        '-c',
        'eval "$("$1" shell init bash)" && echo "$PATH" && complete -p mikro',
        'bash',
        shimPath(dir),
      ],
      {encoding: 'utf8', env: {HOME: dir, PATH: '/usr/bin:/bin'}},
    )
    expect(out).toContain(`${dir}/.local/bin:/usr/bin:/bin\n`)
    expect(out).toContain('-F _mikro')
  })

  it('does not add ~/.local/bin to the PATH twice', () => {
    installShim(dir)
    const out = execFileSync(
      'bash',
      ['-c', 'eval "$("$1" shell init bash)" && echo "$PATH"', 'bash', shimPath(dir)],
      {
        encoding: 'utf8',
        env: {HOME: dir, PATH: `${dir}/.local/bin:/usr/bin:/bin`},
      },
    )
    expect(out).toBe(`${dir}/.local/bin:/usr/bin:/bin\n`)
  })

  // zsh is the macOS default; not every Linux machine has it
  it.skipIf(spawnSync('zsh', ['--version']).status !== 0)(
    'loads the completion system and registers completion in zsh',
    () => {
      installShim(dir)
      const out = execFileSync(
        'zsh',
        [
          '-f',
          '-c',
          'eval "$("$1" shell init zsh)" && print -r -- "$PATH" "$_comps[mikro]"',
          'zsh',
          shimPath(dir),
        ],
        {encoding: 'utf8', env: {HOME: dir, PATH: '/usr/bin:/bin'}},
      )
      expect(out).toBe(`${dir}/.local/bin:/usr/bin:/bin _mikro\n`)
    },
  )
})

// The CLI tells an old installed copy from SHIM_VERSION alone. When the script
// changes, this fails: bump SHIM_VERSION and put the new hash here.
it('SHIM_VERSION covers the current script', () => {
  const hash = createHash('sha256').update(shimScript()).digest('hex').slice(0, 12)
  expect({version: SHIM_VERSION, hash}).toEqual({version: 1, hash: '657e8a7af854'})
})

describe('noticeOutdatedShim', () => {
  it('speaks up only for a shim older than the one this CLI ships', () => {
    const error = vi.spyOn(console, 'error').mockImplementation(() => {})
    noticeOutdatedShim({})
    noticeOutdatedShim({MIKRO_SHIM: ''})
    noticeOutdatedShim({MIKRO_SHIM: String(SHIM_VERSION)})
    noticeOutdatedShim({MIKRO_SHIM: String(SHIM_VERSION + 1)})
    expect(error).not.toHaveBeenCalled()
    noticeOutdatedShim({MIKRO_SHIM: String(SHIM_VERSION - 1)})
    expect(error).toHaveBeenCalledWith(expect.stringContaining('mikro shell install'))
    error.mockRestore()
  })
})

describe('shimTip', () => {
  it('draws a box whose rows are all the same width', () => {
    const rows = shimTip('pnpm', 120).split('\n').slice(1, -1)
    expect(rows[0]).toMatch(/^ {3}╭─+╮$/)
    expect(rows.at(-1)).toMatch(/^ {3}╰─+╯$/)
    expect(new Set(rows.map((row) => row.length)).size).toBe(1)
    expect(rows.join('\n')).toContain('│       pnpm mikro shell install')
    expect(rows.join('\n')).toContain('(Run pnpm mikro shell dismiss to never see this tip again.)')
  })

  it('names the commands of the package manager', () => {
    const tip = shimTip('npm', 120)
    expect(tip).toContain('in any project, without going through `npx`:')
    expect(tip).toContain('npx mikro shell install')
  })

  it('leaves the box out when the terminal is too narrow for it', () => {
    const tip = shimTip('pnpm', 40)
    expect(tip).not.toContain('╭')
    expect(tip).toContain('\n    pnpm mikro shell install\n')
  })
})

describe('shimOfferApplies', () => {
  let dir: string
  let home: string
  let project: string
  const argv = ['node', 'mikro', 'dev']

  function executable(path: string): void {
    mkdirSync(pathlib.dirname(path), {recursive: true})
    writeFileSync(path, '#!/bin/sh\n')
    chmodSync(path, 0o755)
  }

  beforeEach(() => {
    dir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'mikro-offer-')))
    home = pathlib.join(dir, 'home')
    project = pathlib.join(dir, 'project')
    executable(pathlib.join(project, 'node_modules', '.bin', 'mikro'))
    mkdirSync(pathlib.join(project, 'src'))
  })

  afterEach(() => {
    rmSync(dir, {recursive: true, force: true})
  })

  /** As npx and pn start mikro: the project's .bin first on the PATH. */
  const env = () => ({
    PATH: `${pathlib.join(project, 'node_modules', '.bin')}:/usr/bin:/bin`,
    npm_config_user_agent: 'pnpm/10.30.1 npm/? node/v24.0.0 darwin arm64',
  })

  it("applies to a run of a project's mikro without the shim", () => {
    expect(shimOfferApplies(env(), argv, project, home)).toBe(true)
    expect(shimOfferApplies(env(), argv, pathlib.join(project, 'src'), home)).toBe(true)
  })

  it('does not apply to a run through the shim, in CI, or with --json', () => {
    expect(shimOfferApplies({...env(), MIKRO_SHIM: '1'}, argv, project, home)).toBe(false)
    expect(shimOfferApplies({...env(), CI: 'true'}, argv, project, home)).toBe(false)
    expect(shimOfferApplies(env(), [...argv, '--json'], project, home)).toBe(false)
  })

  it('does not apply when mikro was typed on its own, the .bin folder being on the PATH', () => {
    expect(shimOfferApplies({PATH: env().PATH}, argv, project, home)).toBe(false)
  })

  it('does not apply outside a project', () => {
    expect(shimOfferApplies(env(), argv, dir, home)).toBe(false)
  })

  it('does not apply when a `mikro` command is on the PATH already', () => {
    const global = pathlib.join(dir, 'global', 'bin')
    executable(pathlib.join(global, 'mikro'))
    const path = `${env().PATH}:${global}`
    expect(shimOfferApplies({...env(), PATH: path}, argv, project, home)).toBe(false)
  })

  it('does not apply once the shim is there or the tip is dismissed', () => {
    dismissShimTip(home, {})
    expect(shimOfferApplies(env(), argv, project, home)).toBe(false)
    rmSync(pathlib.join(home, '.config'), {recursive: true})
    expect(shimOfferApplies(env(), argv, project, home)).toBe(true)
    installShim(home)
    expect(shimOfferApplies(env(), argv, project, home)).toBe(false)
  })
})
