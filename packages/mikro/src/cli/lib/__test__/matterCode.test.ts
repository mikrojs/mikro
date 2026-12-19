import {describe, expect, it} from 'vitest'

import {
  derivePairingCode,
  encodeProvisionedCode,
  isValidPasscode,
  manualPairingCode,
  qrPayload,
} from '../matterCode.ts'

// The Matter SDK's published test code.
const SDK_TEST_CODE = {passcode: 20202021, discriminator: 3840}
const secret = new Uint8Array(32).fill(7)

describe('manualPairingCode', () => {
  it("matches the Matter SDK's manual code for the test pairing code", () => {
    expect(manualPairingCode(SDK_TEST_CODE)).toBe('34970112332')
  })
})

describe('qrPayload', () => {
  it("matches the Matter SDK's BLE QR payload for the test pairing code", () => {
    expect(qrPayload(SDK_TEST_CODE, {vendorId: 0xfff1, productId: 0x8000, rendezvous: 2})).toBe(
      'MT:Y.K9042C00KA0648G00',
    )
  })
})

describe('derivePairingCode', () => {
  // Every printed label depends on these: a change here changes users' codes.
  it('matches the pinned v1 codes for generations 0 and 1', () => {
    const fixed = new Uint8Array(32).map((_, i) => i)
    expect(derivePairingCode(fixed, 'a1b2c3d4e5', 0)).toEqual({
      passcode: 55928386,
      discriminator: 1242,
    })
    expect(derivePairingCode(fixed, 'a1b2c3d4e5', 1)).toEqual({
      passcode: 83676439,
      discriminator: 2621,
    })
  })

  it('gives the same code for the same device and generation', () => {
    expect(derivePairingCode(secret, 'abc123', 0)).toEqual(derivePairingCode(secret, 'abc123', 0))
  })

  it('gives a different code for another device, generation or secret', () => {
    const base = derivePairingCode(secret, 'abc123', 0)
    expect(derivePairingCode(secret, 'abc124', 0)).not.toEqual(base)
    expect(derivePairingCode(secret, 'abc123', 1)).not.toEqual(base)
    expect(derivePairingCode(new Uint8Array(32).fill(8), 'abc123', 0)).not.toEqual(base)
  })

  it('only gives codes the SDK accepts', () => {
    for (let i = 0; i < 500; i++) {
      const code = derivePairingCode(secret, `device-${i}`, 0)
      expect(isValidPasscode(code.passcode)).toBe(true)
      expect(code.discriminator).toBeLessThanOrEqual(0xfff)
    }
  })
})

describe('isValidPasscode', () => {
  it('refuses the values the SDK refuses', () => {
    for (const passcode of [0, 11111111, 12345678, 87654321, 99999999, 100000000]) {
      expect(isValidPasscode(passcode)).toBe(false)
    }
    expect(isValidPasscode(1)).toBe(true)
    expect(isValidPasscode(99999998)).toBe(true)
  })
})

describe('encodeProvisionedCode', () => {
  it('writes the form the firmware parses', () => {
    expect(encodeProvisionedCode({passcode: 123, discriminator: 4095})).toBe('123 4095')
  })
})
