import {
  existsSync,
  mkdtempSync,
  readFileSync,
  statSync,
  unlinkSync,
  utimesSync,
  writeFileSync,
} from 'node:fs'
import {tmpdir} from 'node:os'
import {join} from 'node:path'

import {describe, expect, it} from 'vitest'

import {
  newMatterSecrets,
  readMatterSecrets,
  updateMatterSecrets,
  writeMatterSecrets,
} from '../matterSecret.ts'

const tmpFile = () => join(mkdtempSync(join(tmpdir(), 'matter-')), 'cfg', 'matter.json')

describe('matter secrets', () => {
  it('reads back written secrets and creates the file with mode 0600', () => {
    const file = tmpFile()
    const secrets = {...newMatterSecrets(), devices: {abc123: 2}}
    writeMatterSecrets(secrets, file)
    expect(readMatterSecrets(file)).toEqual(secrets)
    expect(statSync(file).mode & 0o777).toBe(0o600)
  })

  it('returns undefined when the file does not exist', () => {
    expect(readMatterSecrets(tmpFile())).toBeUndefined()
  })

  it('refuses a file without a valid secret', () => {
    const file = join(mkdtempSync(join(tmpdir(), 'matter-')), 'matter.json')
    for (const content of [JSON.stringify({version: 1, secret: 'c2hvcnQ=', devices: {}}), 'null']) {
      writeFileSync(file, content)
      expect(() => readMatterSecrets(file)).toThrow('holds no valid secret')
    }
  })

  it('writes a version and refuses a file of another version', () => {
    const file = tmpFile()
    writeMatterSecrets(newMatterSecrets(), file)
    const json = JSON.parse(readFileSync(file, 'utf-8')) as Record<string, unknown>
    expect(json.version).toBe(1)
    writeFileSync(file, JSON.stringify({...json, version: 2}))
    expect(() => readMatterSecrets(file)).toThrow('format version 2')
  })

  it('refuses a file without a version', () => {
    const file = tmpFile()
    writeMatterSecrets(newMatterSecrets(), file)
    const {version: _, ...rest} = JSON.parse(readFileSync(file, 'utf-8')) as Record<string, unknown>
    writeFileSync(file, JSON.stringify(rest))
    expect(() => readMatterSecrets(file)).toThrow('has no format version')
  })

  it('keeps one secret and every device when updates run at once', async () => {
    const file = tmpFile()
    const ids = ['a', 'b', 'c', 'd', 'e', 'f']
    await Promise.all(
      ids.map((id) =>
        updateMatterSecrets((current) => {
          const base = current ?? newMatterSecrets()
          return {secret: base.secret, devices: {...base.devices, [id]: 0}}
        }, file),
      ),
    )
    expect(Object.keys(readMatterSecrets(file)!.devices).sort()).toEqual(ids)
  })

  it('takes over a lock left by a process that is gone', async () => {
    const file = tmpFile()
    writeMatterSecrets(newMatterSecrets(), file)
    writeFileSync(`${file}.lock`, '999999999')
    const next = await updateMatterSecrets((current) => current!, file)
    expect(next.secret).toEqual(readMatterSecrets(file)!.secret)
  })

  it('takes over an old empty lock, but waits on a fresh one', async () => {
    const file = tmpFile()
    writeMatterSecrets(newMatterSecrets(), file)
    const lockFile = `${file}.lock`
    writeFileSync(lockFile, '')
    const old = new Date(Date.now() - 60_000)
    utimesSync(lockFile, old, old)
    await updateMatterSecrets((current) => current!, file)
    expect(existsSync(lockFile)).toBe(false)

    writeFileSync(lockFile, '')
    let ran = false
    const pending = updateMatterSecrets((current) => {
      ran = true
      return current!
    }, file)
    await new Promise((resolve) => setTimeout(resolve, 200))
    expect(ran).toBe(false)
    unlinkSync(lockFile)
    await pending
    expect(ran).toBe(true)
  })
})
