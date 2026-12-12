import {mkdirSync, mkdtempSync, realpathSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {afterEach, beforeEach, describe, expect, it} from 'vitest'

import {globalUpdateCommand, projectMikro} from '../globalInstall.ts'

let dir: string
let dirs: {npm: string; yarn: string}

beforeEach(() => {
  dir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'mikro-global-')))
  dirs = {
    npm: pathlib.join(dir, 'prefix', 'lib', 'node_modules'),
    yarn: pathlib.join(dir, 'yarn', 'global', 'node_modules'),
  }
})

afterEach(() => {
  rmSync(dir, {recursive: true, force: true})
})

/** A mikro package in the folder `segments` name, with its `mikro` script. */
function install(...segments: string[]): string {
  const root = pathlib.join(dir, ...segments)
  mkdirSync(pathlib.join(root, 'bin'), {recursive: true})
  writeFileSync(pathlib.join(root, 'package.json'), '{"bin": {"mikro": "bin/mikrojs.js"}}')
  writeFileSync(pathlib.join(root, 'bin', 'mikrojs.js'), '')
  return root
}

describe('globalUpdateCommand', () => {
  it.each([
    [['prefix', 'lib', 'node_modules', 'mikro'], 'npm install -g mikro'],
    [['yarn', 'global', 'node_modules', 'mikro'], 'yarn global add mikro'],
    [['pnpm', 'global', 'v11', '1f76', 'node_modules', 'mikro'], 'pnpm add -g mikro'],
    [['pnpm', 'global', '5', '.pnpm', 'mikro@1.0.0', 'node_modules', 'mikro'], 'pnpm add -g mikro'],
    [['.bun', 'install', 'global', 'node_modules', 'mikro'], 'bun add -g mikro'],
  ])('recognizes a global install in %j', (segments, command) => {
    expect(globalUpdateCommand(install(...segments), dirs)).toBe(command)
  })

  it.each([
    [['project', 'node_modules', 'mikro']],
    [['project', 'node_modules', '.pnpm', 'mikro@1.0.0', 'node_modules', 'mikro']],
    [['.npm', '_npx', 'abc123', 'node_modules', 'mikro']],
    [['repo', 'packages', 'mikro']],
  ])('leaves an install in %j alone', (segments) => {
    expect(globalUpdateCommand(install(...segments), dirs)).toBeUndefined()
  })
})

describe('projectMikro', () => {
  const global = () => install('prefix', 'lib', 'node_modules', 'mikro')

  it('gives the mikro script of the project the working directory is in', () => {
    const project = install('project', 'node_modules', 'mikro')
    const nested = pathlib.join(dir, 'project', 'app', 'lib')
    mkdirSync(nested, {recursive: true})
    expect(projectMikro(global(), nested, dirs)).toBe(pathlib.join(project, 'bin', 'mikrojs.js'))
  })

  it('takes a string `bin` too', () => {
    const project = install('project', 'node_modules', 'mikro')
    writeFileSync(pathlib.join(project, 'package.json'), '{"bin": "bin/mikrojs.js"}')
    expect(projectMikro(global(), pathlib.join(dir, 'project'), dirs)).toBe(
      pathlib.join(project, 'bin', 'mikrojs.js'),
    )
  })

  it('is undefined outside a project', () => {
    const elsewhere = pathlib.join(dir, 'elsewhere')
    mkdirSync(elsewhere)
    expect(projectMikro(global(), elsewhere, dirs)).toBeUndefined()
  })

  it('is undefined inside the global install itself', () => {
    const root = global()
    expect(projectMikro(root, pathlib.join(root, 'bin'), dirs)).toBeUndefined()
  })

  it('skips a node_modules/mikro that has no mikro script', () => {
    const project = install('project', 'node_modules', 'mikro')
    writeFileSync(pathlib.join(project, 'package.json'), '{"name": "mikro"}')
    expect(projectMikro(global(), pathlib.join(dir, 'project'), dirs)).toBeUndefined()
  })

  it('is undefined for an install that is not global, so it runs as asked', () => {
    install('project', 'node_modules', 'mikro')
    const npx = install('.npm', '_npx', 'abc123', 'node_modules', 'mikro')
    expect(projectMikro(npx, pathlib.join(dir, 'project'), dirs)).toBeUndefined()
  })
})
