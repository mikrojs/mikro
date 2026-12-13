import {mkdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {afterEach, beforeEach, describe, expect, it} from 'vitest'

import {hookPath} from '../runHooks.ts'

describe('hookPath', () => {
  let dir: string
  let app: string
  beforeEach(() => {
    dir = mkdtempSync(pathlib.join(tmpdir(), 'mikro-hooks-'))
    app = pathlib.join(dir, 'packages', 'app')
    mkdirSync(app, {recursive: true})
  })
  afterEach(() => {
    rmSync(dir, {recursive: true, force: true})
  })

  const bin = (folder: string) => pathlib.join(folder, 'node_modules', '.bin')

  it("puts the project's .bin and then the pnpm workspace root's before the PATH", () => {
    writeFileSync(pathlib.join(dir, 'pnpm-workspace.yaml'), 'packages: [packages/*]\n')
    expect(hookPath(app, '/usr/bin').split(pathlib.delimiter)).toEqual([
      bin(app),
      bin(dir),
      '/usr/bin',
    ])
  })

  it('finds a workspace root by the workspaces field of its package.json', () => {
    writeFileSync(pathlib.join(dir, 'package.json'), '{"workspaces": ["packages/*"]}')
    expect(hookPath(app, '/usr/bin').split(pathlib.delimiter)).toEqual([
      bin(app),
      bin(dir),
      '/usr/bin',
    ])
  })

  it("adds only the project's .bin outside a workspace", () => {
    writeFileSync(pathlib.join(dir, 'package.json'), '{"name": "unrelated"}')
    expect(hookPath(app, '/usr/bin').split(pathlib.delimiter)).toEqual([bin(app), '/usr/bin'])
  })

  it('adds the .bin once when the project is the workspace root', () => {
    writeFileSync(pathlib.join(app, 'pnpm-workspace.yaml'), '')
    expect(hookPath(app, undefined)).toBe(bin(app))
  })
})
