import {afterEach, describe, expect, test, vi} from 'vitest'

import {formatChangelog} from './changelogFormat.ts'
import type {ParsedCommit} from './commits.ts'

function commit(overrides: Partial<ParsedCommit>): ParsedCommit {
  return {
    type: 'feat',
    scope: null,
    subject: 'do a thing',
    breaking: false,
    header: 'feat: do a thing',
    body: null,
    hash: '0123456789abcdef0123456789abcdef01234567',
    shortHash: '0123456',
    prNumber: null,
    ...overrides,
  }
}

describe('formatChangelog', () => {
  // Default: no GITHUB_REPOSITORY. Individual tests stub it; afterEach restores.
  afterEach(() => {
    vi.unstubAllEnvs()
  })

  test('empty input returns "no notable changes"', () => {
    expect(formatChangelog([])).toMatch(/No notable changes/)
  })

  test('non-conventional commits are skipped', () => {
    const commits = [commit({type: null, subject: 'random non-conventional message'})]
    expect(formatChangelog(commits)).toMatch(/No notable changes/)
  })

  test('groups by section in the canonical order', () => {
    const out = formatChangelog([
      commit({type: 'fix', subject: 'fix the bug'}),
      commit({type: 'feat', subject: 'add the feature'}),
      commit({type: 'chore', subject: 'tidy up'}),
    ])
    const featIdx = out.indexOf('Features')
    const fixIdx = out.indexOf('Bug fixes')
    const otherIdx = out.indexOf('Other')
    expect(featIdx).toBeGreaterThan(-1)
    expect(fixIdx).toBeGreaterThan(featIdx)
    expect(otherIdx).toBeGreaterThan(fixIdx)
  })

  test('breaking changes get their own section, ahead of features', () => {
    const out = formatChangelog([
      commit({type: 'feat', breaking: true, subject: 'big change'}),
      commit({type: 'feat', subject: 'small change'}),
    ])
    expect(out.indexOf('Breaking changes')).toBeLessThan(out.indexOf('Features'))
    // Breaking commit appears in the Breaking section, not in Features.
    const breakingSection = out.slice(out.indexOf('Breaking changes'), out.indexOf('Features'))
    expect(breakingSection).toContain('big change')
    expect(breakingSection).not.toContain('small change')
  })

  test('renders scope as bold prefix', () => {
    const out = formatChangelog([commit({type: 'feat', scope: 'cli', subject: 'new flag'})])
    expect(out).toContain('**cli:** new flag')
  })

  test('uses PR number for ref when available', () => {
    vi.stubEnv('GITHUB_REPOSITORY', 'mikrojs/mikro')
    const out = formatChangelog([commit({type: 'feat', subject: 'thing', prNumber: 42})])
    expect(out).toContain('([#42](https://github.com/mikrojs/mikro/pull/42))')
  })

  test('falls back to short hash when no PR number', () => {
    vi.stubEnv('GITHUB_REPOSITORY', 'mikrojs/mikro')
    const out = formatChangelog([commit({type: 'feat', subject: 'thing', prNumber: null})])
    expect(out).toContain(
      '([0123456](https://github.com/mikrojs/mikro/commit/0123456789abcdef0123456789abcdef01234567))',
    )
  })

  test('omits links when GITHUB_REPOSITORY is not set', () => {
    vi.stubEnv('GITHUB_REPOSITORY', '')
    const out = formatChangelog([commit({type: 'feat', subject: 'thing', prNumber: 42})])
    expect(out).toContain('(#42)')
    expect(out).not.toContain('https://github.com')
  })

  test('skips empty sections', () => {
    const out = formatChangelog([commit({type: 'feat', subject: 'thing'})])
    expect(out).toContain('Features')
    expect(out).not.toContain('Bug fixes')
    expect(out).not.toContain('Performance')
  })

  test('escapes angle brackets in subjects so GFM does not eat them', () => {
    // Without escaping, `<Ctrl+C>` would be interpreted as an unknown HTML
    // tag and visually swallowed by the GitHub markdown renderer.
    const out = formatChangelog([commit({type: 'feat', subject: 'handle <Ctrl+C> gracefully'})])
    expect(out).toContain('handle \\<Ctrl+C\\> gracefully')
    expect(out).not.toContain('<Ctrl+C>')
  })

  test('puts changeset notes under the commit that added them', () => {
    vi.stubEnv('GITHUB_REPOSITORY', '')
    const out = formatChangelog(
      [commit({type: 'feat', subject: 'big change', breaking: true}), commit({hash: 'b'})],
      new Map([['0123456789abcdef0123456789abcdef01234567', ['Migrate:\n\n```ts\n<x>\n```']]]),
    )
    expect(out).toContain('- big change (0123456)\n\n  Migrate:\n\n  ```ts\n  <x>\n  ```\n')
    expect(out).toContain('- do a thing (0123456)\n')
  })

  test('escapes angle brackets in scopes too', () => {
    const out = formatChangelog([commit({type: 'feat', scope: '<cli>', subject: 'thing'})])
    expect(out).toContain('**\\<cli\\>:**')
  })
})
