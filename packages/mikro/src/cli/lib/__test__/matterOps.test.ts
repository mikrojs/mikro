import {mkdtempSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {join} from 'node:path'

import {of} from 'rxjs'
import {beforeEach, describe, expect, it, vi} from 'vitest'

import {
  decommissionDevice,
  formatCodeInfo,
  type MatterSession,
  provisionDevice,
  qrCodeSvg,
} from '../matterOps.ts'
import {readMatterSecrets} from '../matterSecret.ts'
import type {ReadyEvent} from '../session.ts'

const config = vi.hoisted(() => ({dir: ''}))
vi.mock('../envPaths.ts', () => ({
  paths: {
    get config() {
      return config.dir
    },
  },
}))

beforeEach(() => {
  config.dir = mkdtempSync(join(tmpdir(), 'matter-ops-'))
})

const ready = {id: 'dev1', features: ['matter'], protocolRev: 3} as unknown as ReadyEvent

function fakeSession(overrides: Partial<MatterSession> = {}) {
  const set = vi.fn(() => Promise.resolve())
  const session = {
    kv: {set},
    awaitReady$: () => of(ready),
    matterDecommission: vi.fn(() => Promise.resolve('done' as const)),
    ...overrides,
  } as unknown as MatterSession
  return {session, set}
}

const info = {
  deviceId: '74pchvbmsr',
  generation: 0,
  manualCode: '04588248856',
  qrCode: 'MT:Y.K90WED1277997AQ10',
}

describe('formatCodeInfo', () => {
  it('draws the QR code above the code lines', () => {
    const lines = formatCodeInfo(info).split('\n')
    expect(lines.slice(-3)).toEqual([
      'Device:      74pchvbmsr',
      'Manual code: 0458-824-8856',
      'QR payload:  MT:Y.K90WED1277997AQ10',
    ])
    const qr = lines.slice(0, -3)
    // A version 2 code (25 modules) plus a two-module border, two rows a line
    expect(qr.length).toBe(15)
    expect(qr.every((line) => line.length === 29 && /^[█▀▄ ]+$/.test(line))).toBe(true)
  })
})

describe('qrCodeSvg', () => {
  it('returns an SVG document', () => {
    expect(qrCodeSvg(info)).toMatch(/^<svg[\s\S]*<\/svg>$/)
  })
})

describe('provisionDevice', () => {
  it('keeps the code on a second provision and changes it on rotate', async () => {
    const {session, set} = fakeSession()
    const restart = vi.fn()
    const first = await provisionDevice(session, ready, false, restart)
    const again = await provisionDevice(session, ready, false, restart)
    const rotated = await provisionDevice(session, ready, true, restart)
    expect(first.ok && again.ok && rotated.ok).toBe(true)
    if (!first.ok || !again.ok || !rotated.ok) return
    expect([first.value.generation, again.value.generation, rotated.value.generation]).toEqual([
      0, 0, 1,
    ])
    expect(again.value.manualCode).toBe(first.value.manualCode)
    expect(rotated.value.manualCode).not.toBe(first.value.manualCode)
    expect(set).toHaveBeenCalledTimes(3)
    expect(restart).toHaveBeenCalledTimes(3)
  })

  it('does not restart the device when the code cannot be written', async () => {
    const {session} = fakeSession({
      kv: {set: () => Promise.reject(new Error('link lost'))} as unknown as MatterSession['kv'],
    })
    const restart = vi.fn()
    const result = await provisionDevice(session, ready, false, restart)
    expect(result.ok).toBe(false)
    if (!result.ok) expect(result.error).toContain('link lost')
    expect(restart).not.toHaveBeenCalled()
    // The host keeps the generation, so provision writes the same code again.
    expect(readMatterSecrets(join(config.dir, 'matter.json'))?.devices).toEqual({dev1: 0})
  })

  it('refuses firmware without Matter before touching the device', async () => {
    const {session, set} = fakeSession()
    const result = await provisionDevice(
      session,
      {...ready, features: ['wifi']} as ReadyEvent,
      false,
      vi.fn(),
    )
    expect(result).toMatchObject({
      ok: false,
      error: "This device's firmware does not include Matter",
    })
    expect(set).not.toHaveBeenCalled()
  })

  it('refuses Matter firmware that predates provisioned codes', async () => {
    const {session, set} = fakeSession()
    for (const old of [{protocolRev: 2}, {protocolRev: undefined}, {features: undefined}]) {
      const result = await provisionDevice(
        session,
        {...ready, ...old} as ReadyEvent,
        false,
        vi.fn(),
      )
      expect(result).toMatchObject({ok: false})
    }
    expect(set).not.toHaveBeenCalled()
  })

  it('asks for a newer mikro when matter.json has a newer format', async () => {
    writeFileSync(join(config.dir, 'matter.json'), JSON.stringify({version: 2}))
    const {session, set} = fakeSession()
    const result = await provisionDevice(session, ready, false, vi.fn())
    expect(result).toMatchObject({ok: false, fix: 'Update mikro'})
    expect(set).not.toHaveBeenCalled()
  })
})

describe('decommissionDevice', () => {
  const decommission = (impl: () => Promise<'done' | 'not-started'>) =>
    decommissionDevice(fakeSession({matterDecommission: impl}).session, ready)

  it('returns the device id once the device took the command', async () => {
    expect(await decommission(() => Promise.resolve('done'))).toEqual({ok: true, value: 'dev1'})
  })

  it('says Matter is not running for not-started', async () => {
    const result = await decommission(() => Promise.resolve('not-started'))
    expect(result).toMatchObject({ok: false})
    if (!result.ok) expect(result.error).toContain('Matter is not running')
  })

  it('reports a timeout with a way out', async () => {
    const result = await decommission(() => Promise.reject(new Error('Device did not respond')))
    expect(result).toMatchObject({ok: false, error: 'Device did not respond'})
  })
})
