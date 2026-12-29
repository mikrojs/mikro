import {describe, expect, it} from 'vitest'

import {diffEnv, formatEnvDiff, planEnv} from '../envSync.ts'
import type {EnvVar} from '../session.ts'

const plain = (key: string, value = 'v'): EnvVar => ({key, value, secret: false})
const secret = (key: string, value = ''): EnvVar => ({key, value, secret: true})

describe('planEnv', () => {
  const mode = plain('MIKRO_ENV', 'production')

  it('writes only MIKRO_ENV when comparing', () => {
    expect(planEnv([plain('A')], 'production', 'compare')).toEqual({
      envVars: [mode],
      compareEnv: [plain('A')],
    })
  })

  it('writes MIKRO_ENV from .env once, under both policies', () => {
    const own = secret('MIKRO_ENV', 'staging')
    for (const policy of ['compare', 'mirror'] as const) {
      const {envVars} = planEnv([own, plain('A')], 'production', policy)
      expect(envVars!.filter((v) => v.key === 'MIKRO_ENV')).toEqual([own])
    }
  })

  it('compares nothing without .env variables', () => {
    expect(planEnv([], 'production', 'compare')).toEqual({envVars: [mode]})
  })

  it('deletes only when mirroring', () => {
    expect(planEnv([plain('A')], 'production', 'compare').pruneEnv).toBeUndefined()
    expect(planEnv([], 'simulator', 'mirror').pruneEnv).toBe(true)
  })
})

describe('diffEnv', () => {
  it('sorts variables into the four groups and leaves MIKRO_ENV out', () => {
    const local = [plain('SAME'), plain('NEW'), plain('URL', 'a'), secret('TOKEN', 's')]
    const device = [
      plain('MIKRO_ENV', 'test'),
      plain('SAME'),
      plain('URL', 'b'),
      secret('TOKEN'),
      plain('OLD'),
    ]
    expect(diffEnv(local, device)).toEqual({
      missing: ['NEW'],
      different: ['URL'],
      unknown: ['TOKEN'],
      extra: ['OLD'],
    })
  })
})

describe('diffEnv secret flag', () => {
  it('reports a variable whose value is the same but whose secret flag differs', () => {
    const local = [secret('A', 'v'), plain('B')]
    const device = [plain('A'), secret('B')]
    const same = new Map([['B', true]])
    expect(diffEnv(local, device, same).different).toEqual(['A', 'B'])
    // Known without the device comparing the value.
    expect(diffEnv(local, device)).toMatchObject({different: ['A', 'B'], unknown: []})
  })
})

describe('formatEnvDiff', () => {
  const none = {missing: [], different: [], unknown: [], extra: []}

  it('is silent when nothing differs', () => {
    expect(formatEnvDiff(none, ['.env'], 'WRITE')).toBeUndefined()
  })

  it('does not warn when only secrets could not be compared', () => {
    const notice = formatEnvDiff({...none, unknown: ['TOKEN']}, ['.env'], 'WRITE')
    expect(notice?.type).toBe('info')
    expect(notice?.text).toContain('TOKEN')
  })

  it('names each difference, the command that removes them and what it deletes', () => {
    const diff = {...none, missing: ['A'], extra: ['LONG']}
    expect(formatEnvDiff(diff, ['.env', '.env.test'], 'WRITE')?.text).toBe(
      [
        'The device does not match .env and .env.test:',
        '  A     not on the device',
        '  LONG  only on the device',
        'To make it match, deleting LONG: WRITE',
      ].join('\n'),
    )
  })

  it('says that a name over the limit has to be shortened first', () => {
    const diff = {...none, missing: ['EXACTLY15CHARS_', 'SIXTEEN_CHARS_16']}
    expect(formatEnvDiff(diff, ['.env'], 'WRITE')?.text).toBe(
      [
        'The device does not match .env:',
        '  EXACTLY15CHARS_   not on the device',
        '  SIXTEEN_CHARS_16  name over 15 characters, cannot be written',
        'To make it match: shorten the long names, then WRITE',
      ].join('\n'),
    )
  })
})
