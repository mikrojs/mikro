import {afterEach, describe, expect, test, vi} from 'vitest'

import {notInstallableReason, packageVersionUrl, tarballUrl} from './registry.ts'

const REG = 'https://registry.npmjs.org'

describe('packageVersionUrl', () => {
  test('unscoped package', () => {
    expect(packageVersionUrl(REG, 'mikro', '0.10.0')).toBe(`${REG}/mikro/0.10.0`)
  })

  test('scoped package URL-encodes the @ and slash', () => {
    expect(packageVersionUrl(REG, '@mikrojs/native', '0.10.0-next.7.gabc1234')).toBe(
      `${REG}/%40mikrojs%2Fnative/0.10.0-next.7.gabc1234`,
    )
  })

  test('trims trailing slashes from the registry base', () => {
    expect(packageVersionUrl('https://r.example.com//', 'mikro', '1.0.0')).toBe(
      'https://r.example.com/mikro/1.0.0',
    )
  })
})

describe('tarballUrl', () => {
  const packument = {
    versions: {'1.0.0': {dist: {tarball: 'https://r.example.com/mikro/-/mikro-1.0.0.tgz'}}},
  }

  test('returns the tarball of a listed version', () => {
    expect(tarballUrl(packument, '1.0.0')).toBe('https://r.example.com/mikro/-/mikro-1.0.0.tgz')
  })

  test('is undefined while the version is not listed yet', () => {
    expect(tarballUrl(packument, '1.0.1')).toBeUndefined()
    expect(tarballUrl({}, '1.0.0')).toBeUndefined()
  })
})

describe('notInstallableReason', () => {
  afterEach(() => vi.unstubAllGlobals())

  const TARBALL = 'https://r.example.com/mikro/-/mikro-1.0.0.tgz'
  const listed = (): Response => Response.json({versions: {'1.0.0': {dist: {tarball: TARBALL}}}})

  // Answers the tarball URL with `tarball` and anything else with `metadata`.
  function stubFetch(metadata: Response | Error, tarball: Response | Error = new Response()) {
    vi.stubGlobal('fetch', async (url: string) => {
      const res = url === TARBALL ? tarball : metadata
      if (res instanceof Error) throw res
      return res
    })
  }

  test('is undefined once the version is listed and its tarball answers', async () => {
    stubFetch(listed())
    expect(await notInstallableReason('mikro', '1.0.0')).toBeUndefined()
  })

  test('reports a failed request instead of throwing', async () => {
    stubFetch(new Error('ECONNRESET'))
    expect(await notInstallableReason('mikro', '1.0.0')).toBe('request failed: ECONNRESET')
  })

  test('reports an HTTP error from the install metadata', async () => {
    stubFetch(new Response(null, {status: 503}))
    expect(await notInstallableReason('mikro', '1.0.0')).toBe('install metadata answers HTTP 503')
  })

  test('reports a version that is not listed yet', async () => {
    stubFetch(Response.json({versions: {}}))
    expect(await notInstallableReason('mikro', '1.0.0')).toBe('not in the install metadata yet')
  })

  test('reports a tarball that does not answer yet', async () => {
    stubFetch(listed(), new Response(null, {status: 404}))
    expect(await notInstallableReason('mikro', '1.0.0')).toBe('tarball answers HTTP 404')
  })
})
