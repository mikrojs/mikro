import {describe, expect, test} from 'vitest'

import {holdingTagFor} from '../util/constants.ts'
import {moveNextToRelease, moveTags, newerTagged, waitUntilInstallable} from './promote.ts'

describe('newerTagged', () => {
  test('flags a tag that points at a newer version', () => {
    const specs = [
      {name: 'mikro', version: '0.25.0', current: '0.26.0'},
      {name: '@mikrojs/native', version: '0.25.0', current: '0.24.0'},
    ]
    expect(newerTagged(specs).map((s) => s.name)).toEqual(['mikro'])
  })

  test('allows the same version (re-run after a partial promotion) and a missing tag', () => {
    const specs = [
      {name: 'mikro', version: '0.25.0', current: '0.25.0'},
      {name: '@mikrojs/native', version: '0.25.0', current: undefined},
    ]
    expect(newerTagged(specs)).toEqual([])
  })

  test('orders preview versions by their build time', () => {
    const specs = [
      {
        name: 'mikro',
        version: '0.25.0-pr-12.20261214100000',
        current: '0.25.0-pr-12.20261214110000',
      },
      {
        name: '@mikrojs/native',
        version: '0.24.1-pr-12.20261214110000',
        current: '0.25.0-pr-12.20261214100000',
      },
    ]
    expect(newerTagged(specs).map((s) => s.name)).toEqual(['mikro'])
  })
})

describe('holdingTagFor', () => {
  test('gives each tag its own holding tag', () => {
    expect(holdingTagFor('latest')).toBe('pending-latest')
    expect(holdingTagFor('pr-12')).toBe('pending-pr-12')
  })

  test('refuses a holding tag as the tag to promote to', () => {
    expect(() => holdingTagFor('pending-latest')).toThrow()
  })
})

// In-memory dist-tags; npm() applies `dist-tag add/rm` and records the calls.
function fakeRegistry(tags: Record<string, Record<string, string>>) {
  const calls: string[] = []
  return {
    calls,
    tags,
    readDistTags: async (name: string) => ({...tags[name]}),
    npm: (argv: string[]) => {
      calls.push(argv.join(' '))
      const [, op = '', target = '', tag = ''] = argv
      if (op === 'add') {
        const at = target.lastIndexOf('@')
        const name = target.slice(0, at)
        tags[name] = {...tags[name], [tag]: target.slice(at + 1)}
      } else if (op === 'rm') {
        tags[target] = Object.fromEntries(
          Object.entries(tags[target] ?? {}).filter(([t]) => t !== tag),
        )
      }
    },
  }
}

const SPECS = [
  {name: 'mikro', version: '0.25.0'},
  {name: '@mikrojs/quickjs', version: '0.25.0'},
]

describe('moveTags', () => {
  test('moves the tag and drops the holding tag', async () => {
    const reg = fakeRegistry({
      mikro: {latest: '0.24.0', 'pending-latest': '0.25.0'},
      '@mikrojs/quickjs': {latest: '0.24.0', 'pending-latest': '0.25.0'},
    })
    await moveTags(SPECS, 'latest', reg)
    expect(reg.tags).toEqual({mikro: {latest: '0.25.0'}, '@mikrojs/quickjs': {latest: '0.25.0'}})
  })

  test('a re-run skips packages already moved', async () => {
    const reg = fakeRegistry({
      mikro: {latest: '0.25.0'},
      '@mikrojs/quickjs': {latest: '0.24.0', 'pending-latest': '0.25.0'},
    })
    await moveTags(SPECS, 'latest', reg)
    expect(reg.calls).toEqual([
      'dist-tag add @mikrojs/quickjs@0.25.0 latest',
      'dist-tag rm @mikrojs/quickjs pending-latest',
    ])
  })

  test('keeps a holding tag that a newer publish moved', async () => {
    const reg = fakeRegistry({
      mikro: {latest: '0.24.0', 'pending-latest': '0.26.0'},
      '@mikrojs/quickjs': {latest: '0.24.0', 'pending-latest': '0.26.0'},
    })
    await moveTags(SPECS, 'latest', reg)
    expect(reg.tags.mikro).toEqual({latest: '0.25.0', 'pending-latest': '0.26.0'})
  })

  test('refuses to move latest to an older version, and moves nothing', async () => {
    const reg = fakeRegistry({
      mikro: {latest: '0.24.0'},
      '@mikrojs/quickjs': {latest: '0.26.0'},
    })
    await expect(moveTags(SPECS, 'latest', reg)).rejects.toThrow(/older release/)
    expect(reg.calls).toEqual([])
  })

  test('keeps the holding tags when a tag move fails', async () => {
    const reg = fakeRegistry({
      mikro: {latest: '0.24.0', 'pending-latest': '0.25.0'},
      '@mikrojs/quickjs': {latest: '0.24.0', 'pending-latest': '0.25.0'},
    })
    const npm = reg.npm
    reg.npm = (argv) => {
      if (argv[2] === '@mikrojs/quickjs@0.25.0') throw new Error('npm exited with 1')
      npm(argv)
    }
    await expect(moveTags(SPECS, 'latest', reg)).rejects.toThrow()
    expect(reg.tags.mikro).toEqual({latest: '0.25.0', 'pending-latest': '0.25.0'})
  })

  test('refuses to move a preview tag to an older preview', async () => {
    const reg = fakeRegistry({
      mikro: {'pr-12': '0.25.0-pr-12.20261214110000'},
      '@mikrojs/quickjs': {'pr-12': '0.25.0-pr-12.20261214110000'},
    })
    const specs = SPECS.map((s) => ({...s, version: '0.25.0-pr-12.20261214100000'}))
    await expect(moveTags(specs, 'pr-12', reg)).rejects.toThrow(/older release/)
  })

  test('moves a preview tag to a newer preview with a lower version', async () => {
    const reg = fakeRegistry({
      mikro: {'pr-12': '0.26.0-pr-12.20261214100000'},
      '@mikrojs/quickjs': {'pr-12': '0.26.0-pr-12.20261214100000'},
    })
    const specs = SPECS.map((s) => ({...s, version: '0.25.1-pr-12.20261214110000'}))
    await moveTags(specs, 'pr-12', reg)
    expect(reg.tags.mikro?.['pr-12']).toBe('0.25.1-pr-12.20261214110000')
  })
})

describe('moveNextToRelease', () => {
  test('moves next from an older preview or release, and sets a missing one', async () => {
    const reg = fakeRegistry({
      mikro: {latest: '0.25.0', next: '0.25.0-next.20261214100000'},
      '@mikrojs/quickjs': {latest: '0.25.0'},
    })
    await moveNextToRelease(SPECS, reg)
    expect(reg.tags.mikro?.next).toBe('0.25.0')
    expect(reg.tags['@mikrojs/quickjs']?.next).toBe('0.25.0')
  })

  test('leaves next on the release or on a newer preview', async () => {
    const reg = fakeRegistry({
      mikro: {next: '0.25.0'},
      '@mikrojs/quickjs': {next: '0.26.0-next.20261214100000'},
    })
    await moveNextToRelease(SPECS, reg)
    expect(reg.calls).toEqual([])
  })
})

describe('waitUntilInstallable', () => {
  test('polls until every package is installable', async () => {
    let polls = 0
    const reg = {
      notInstallableReason: async (name: string) =>
        name === '@mikrojs/quickjs' && polls++ < 2 ? 'not in the install metadata yet' : undefined,
    }
    await waitUntilInstallable(SPECS, Date.now() + 60_000, reg, 0)
    expect(polls).toBe(3)
  })

  test('fails at the deadline, naming what is missing', async () => {
    const reg = {
      notInstallableReason: async (name: string) =>
        name === '@mikrojs/quickjs' ? 'tarball answers HTTP 404' : undefined,
    }
    await expect(waitUntilInstallable(SPECS, Date.now() - 1, reg, 0)).rejects.toThrow(
      /@mikrojs\/quickjs@0.25.0/,
    )
  })
})
