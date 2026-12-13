import {chmodSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import {mikroCommand, pmFromUserAgent, rerunCommand} from '../pkgManager.ts'

const originalArgv = process.argv

function stubInvocation(opts: {argv: string[]; lifecycleEvent?: string; userAgent?: string}): void {
  process.argv = ['/usr/bin/node', '/path/to/mikro', ...opts.argv]
  vi.stubEnv('npm_lifecycle_event', opts.lifecycleEvent)
  vi.stubEnv('npm_config_user_agent', opts.userAgent)
}

// no `mikro` on the PATH, whatever this machine has
beforeEach(() => {
  vi.stubEnv('PATH', '')
})

afterEach(() => {
  process.argv = originalArgv
  vi.unstubAllEnvs()
})

describe('rerunCommand', () => {
  it('renders pm + script name + trailing args when run via a package.json script', () => {
    stubInvocation({
      argv: ['dev', 'app/debug/wifi.ts'],
      lifecycleEvent: 'dev',
      userAgent: 'pnpm/10.30.1 npm/? node/v24.0.0 darwin arm64',
    })
    expect(rerunCommand('pnpm')).to.equal('pnpm dev app/debug/wifi.ts')
  })

  it('prefers the invoking pm from the user agent over the detected pm', () => {
    stubInvocation({
      argv: ['dev'],
      lifecycleEvent: 'dev',
      userAgent: 'yarn/1.22.0 npm/? node/v24.0.0 darwin arm64',
    })
    expect(rerunCommand('npm')).to.equal('yarn dev')
  })

  it('uses "npm run <script> --" for npm-run scripts with trailing args', () => {
    stubInvocation({
      argv: ['dev', 'app.ts'],
      lifecycleEvent: 'dev',
      userAgent: 'npm/11.0.0 node/v24.0.0 darwin arm64 workspaces/false',
    })
    expect(rerunCommand('npm')).to.equal('npm run dev -- app.ts')
  })

  it('uses "bun run <script>" for bun-run scripts', () => {
    stubInvocation({
      argv: ['dev', 'app.ts'],
      lifecycleEvent: 'dev',
      userAgent: 'bun/1.3.0 npm/? node/v24.0.0 darwin arm64',
    })
    expect(rerunCommand('bun')).to.equal('bun run dev app.ts')
  })

  it('treats the npx lifecycle event as a direct invocation', () => {
    stubInvocation({
      argv: ['dev', 'app.ts'],
      lifecycleEvent: 'npx',
      userAgent: 'npm/11.0.0 node/v24.0.0 darwin arm64 workspaces/false',
    })
    expect(rerunCommand('npm')).to.equal('npx mikro dev app.ts')
  })

  it('falls back to a mikro invocation with the full argv when not run via a script', () => {
    stubInvocation({argv: ['deploy', '--yes']})
    expect(rerunCommand('pnpm')).to.equal('pnpm mikro deploy --yes')
  })
})

describe('mikroCommand', () => {
  let dir: string
  beforeEach(() => {
    dir = mkdtempSync(pathlib.join(tmpdir(), 'mikro-pm-'))
  })
  afterEach(() => {
    rmSync(dir, {recursive: true, force: true})
  })

  it('goes through the package manager when no `mikro` is on the PATH', () => {
    expect(mikroCommand('pnpm', 'dev')).to.equal('pnpm mikro dev')
    expect(mikroCommand('npm', 'dev')).to.equal('npx mikro dev')
  })

  it('names plain `mikro` when the shell finds one', () => {
    const file = pathlib.join(dir, 'mikro')
    writeFileSync(file, '#!/bin/sh\n')
    chmodSync(file, 0o755)
    vi.stubEnv('PATH', dir)
    expect(mikroCommand('pnpm', 'dev')).to.equal('mikro dev')
  })
})

describe('pmFromUserAgent', () => {
  it('names the package manager that started the process', () => {
    const agent = (npm_config_user_agent: string) => pmFromUserAgent({npm_config_user_agent})
    expect(agent('bun/1.3.9 npm/? node/v24.3.0 darwin arm64')).to.equal('bun')
    expect(agent('pnpm/10.30.1 npm/? node/v24.0.0 darwin arm64')).to.equal('pnpm')
    expect(agent('npm/11.12.1 node/v24.15.0 darwin arm64 workspaces/false')).to.equal('npm')
  })

  it('is undefined when mikro was started without a package manager', () => {
    expect(pmFromUserAgent({})).to.equal(undefined)
    expect(pmFromUserAgent({npm_config_user_agent: 'deno/2.0.0'})).to.equal(undefined)
  })
})
