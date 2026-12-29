import {mkdtempSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {afterEach, beforeEach, describe, expect, it} from 'vitest'

import {loadDeviceEnv, loadEnvFiles, validateNvsKeys} from '../deploy.ts'

describe('loadEnvFiles', () => {
  let cwd: string

  beforeEach(() => {
    cwd = mkdtempSync(pathlib.join(tmpdir(), 'loadEnv-'))
  })

  afterEach(() => {
    rmSync(cwd, {recursive: true, force: true})
  })

  it('returns empty when nothing exists', async () => {
    expect(await loadEnvFiles({cwd, mode: 'development'})).to.deep.equal([])
  })

  it('marks .env entries as secret by default', async () => {
    writeFileSync(pathlib.join(cwd, '.env'), 'FOO=bar\n')
    expect(await loadEnvFiles({cwd, mode: 'development'})).to.deep.equal([
      {key: 'FOO', value: 'bar', secret: true},
    ])
  })

  it('honors @no-secret annotation in .env', async () => {
    writeFileSync(pathlib.join(cwd, '.env'), '# @no-secret\nFOO=bar\nBAZ=qux\n')
    expect(await loadEnvFiles({cwd, mode: 'development'})).to.deep.equal([
      {key: 'FOO', value: 'bar', secret: false},
      {key: 'BAZ', value: 'qux', secret: true},
    ])
  })

  it('layers .env.<mode> over .env (last wins)', async () => {
    writeFileSync(pathlib.join(cwd, '.env'), 'FOO=base\nSHARED=base\n')
    writeFileSync(pathlib.join(cwd, '.env.production'), 'FOO=prod\n')
    const vars = await loadEnvFiles({cwd, mode: 'production'})
    const byKey = Object.fromEntries(vars.map((v) => [v.key, v.value]))
    expect(byKey).to.deep.equal({FOO: 'prod', SHARED: 'base'})
  })

  it('reads explicit envFiles instead of the discovered ones, last wins', async () => {
    writeFileSync(pathlib.join(cwd, '.env'), 'FOO=base\nAUTO=1\n')
    const envFile = ['a.env', 'b.env'].map((name) => pathlib.join(cwd, name))
    writeFileSync(envFile[0]!, 'FOO=a\nBAR=a\n')
    writeFileSync(envFile[1]!, 'BAR=b\n')
    const vars = await loadEnvFiles({cwd, mode: 'development', envFile})
    expect(vars).to.deep.equal([
      {key: 'FOO', value: 'a', secret: true},
      {key: 'BAR', value: 'b', secret: true},
    ])
  })

  it('throws when explicit envFile is missing', async () => {
    await expect(
      loadEnvFiles({cwd, mode: 'development', envFile: [pathlib.join(cwd, 'missing')]}),
    ).rejects.toThrow(/Env file not found/)
  })

  it('does not throw when auto-discovered files are missing', async () => {
    expect(await loadEnvFiles({cwd, mode: 'production'})).to.deep.equal([])
  })

  // Everything returned here is written to the device's NVS. MIKRO_OTA_TOKEN
  // publishes builds and enrols devices for the whole fleet, and its name is
  // exactly at the 15-character NVS limit, so nothing else would stop it: one
  // recovered board would hand over every other.
  it('never deploys the registry token, wherever it was set', async () => {
    writeFileSync(pathlib.join(cwd, '.env'), 'FOO=bar\nMIKRO_OTA_TOKEN=tok_fleet_secret\n')
    writeFileSync(pathlib.join(cwd, '.env.production'), 'MIKRO_OTA_TOKEN=tok_also_here\n')
    const vars = await loadEnvFiles({cwd, mode: 'production'})
    expect(vars.map((v) => v.key)).to.deep.equal(['FOO'])
    expect(JSON.stringify(vars)).not.to.contain('tok_')
  })
})

describe('loadDeviceEnv', () => {
  let cwd: string
  const file = (name: string, content: string) => {
    writeFileSync(pathlib.join(cwd, name), content)
    return pathlib.join(cwd, name)
  }

  beforeEach(() => {
    cwd = mkdtempSync(pathlib.join(tmpdir(), 'deviceEnv-'))
  })

  afterEach(() => {
    rmSync(cwd, {recursive: true, force: true})
  })

  it('compares the files it finds, and names the options that write them', async () => {
    const files = [file('.env', 'A=1\n'), file('.env.test', 'B=1\n')]
    const env = await loadDeviceEnv({cwd, mode: 'test'})
    expect(env.policy).toBe('compare')
    expect(env.vars.map((v) => v.key)).toEqual(['A', 'B'])
    expect(env.files).toEqual(files)
    expect(env.writeOptions).toBe(`--env-file ${files[0]} --env-file ${files[1]}`)
  })

  it('writes only the named files, the last one winning', async () => {
    file('.env', 'FOUND=1\n')
    const envFile = [file('a.env', 'A=1\nB=1\n'), file('b.env', 'B=2\n')]
    const env = await loadDeviceEnv({cwd, mode: 'test', envFile})
    expect(env.policy).toBe('mirror')
    expect(env.vars.map((v) => `${v.key}=${v.value}`)).toEqual(['A=1', 'B=2'])
  })

  it('refuses a named file that would empty the device', async () => {
    for (const content of ['', 'MIKRO_ENV=staging\n', 'MIKRO_OTA_TOKEN=t\n']) {
      const envFile = [file('empty.env', content)]
      await expect(loadDeviceEnv({cwd, mode: 'test', envFile})).rejects.toThrow(/No variables in/)
    }
  })

  it('checks name lengths only in files it writes', async () => {
    const envFile = [file('.env', 'NAME_THAT_IS_TOO_LONG=1\n')]
    await expect(loadDeviceEnv({cwd, mode: 'test', envFile})).rejects.toThrow(/exceed NVS limit/)
    expect((await loadDeviceEnv({cwd, mode: 'test'})).policy).toBe('compare')
  })
})

describe('validateNvsKeys', () => {
  it('passes when all keys are within the limit', () => {
    expect(() =>
      validateNvsKeys([
        {key: 'SHORT', value: 'x', secret: false},
        {key: 'EXACTLY15CHARS_', value: 'x', secret: false},
      ]),
    ).not.to.throw()
  })

  it('reports every overlong key in a single error', () => {
    expect(() =>
      validateNvsKeys([
        {key: 'OK', value: 'x', secret: false},
        {key: 'TOO_LONG_KEY_NAME', value: 'x', secret: false},
        {key: 'ANOTHER_VERY_LONG_KEY', value: 'x', secret: false},
      ]),
    ).to.throw(/TOO_LONG_KEY_NAME[\s\S]*ANOTHER_VERY_LONG_KEY/)
  })
})
