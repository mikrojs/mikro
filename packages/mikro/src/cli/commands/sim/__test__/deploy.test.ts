import {mkdirSync, mkdtempSync, realpathSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {of} from 'rxjs'
import {afterEach, beforeEach, expect, it, vi} from 'vitest'

import type {DeployEvent, DeployOptions} from '../../../lib/session.ts'
import {run} from '../deploy.ts'

const deploys = vi.hoisted((): DeployOptions[] => [])

vi.mock('../../../lib/openSim.ts', () => ({
  openSim: async () => ({
    session: {
      deploy(options: DeployOptions) {
        deploys.push(options)
        return of<DeployEvent[]>(
          {type: 'env_changed', changed: ['A'], removed: ['OLD']},
          {type: 'complete', deployed: true, stats: {put: 1, kept: 0}},
        )
      },
      close() {},
    },
    transport: {close() {}},
  }),
}))

const originalCwd = process.cwd()
let dir: string

beforeEach(() => {
  dir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'sim-deploy-')))
  writeFileSync(
    pathlib.join(dir, 'package.json'),
    JSON.stringify({name: 'fixture', version: '0.0.0', type: 'module', main: './app/main.ts'}),
  )
  mkdirSync(pathlib.join(dir, 'app'))
  writeFileSync(pathlib.join(dir, 'app', 'main.ts'), 'console.log(1)\n')
  writeFileSync(pathlib.join(dir, '.env'), 'A=1\n')
  process.chdir(dir)
})

afterEach(() => {
  vi.restoreAllMocks()
  process.chdir(originalCwd)
  rmSync(dir, {recursive: true, force: true})
})

it('writes .env, deletes the rest and reports it', async () => {
  const lines: string[] = []
  vi.spyOn(process.stdout, 'write').mockImplementation((chunk) => {
    lines.push(String(chunk))
    return true
  })
  vi.spyOn(process, 'exit').mockImplementation((() => {}) as never)

  await run({json: true, noBytecode: true})

  expect(deploys).toHaveLength(1)
  expect(deploys[0]!.envVars!.map((v) => v.key)).toEqual(['MIKRO_ENV', 'A'])
  expect(deploys[0]!.pruneEnv).toBe(true)
  expect(lines.map((line) => JSON.parse(line))).toContainEqual({
    type: 'env_changed',
    changed: ['A'],
    removed: ['OLD'],
  })
})
