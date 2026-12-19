import {createHmac} from 'node:crypto'

/**
 * Matter pairing codes derived on the host with HMAC-SHA256 over the device id
 * and generation, keyed with a host secret. The device receives only the pairing code.
 */

export interface PairingCode {
  passcode: number
  discriminator: number
}

const LABEL = 'mikro/matter/pairing/v1'
const MAX_PASSCODE = 99999998
// What the SDK's SetupPayload::IsValidSetupPIN() refuses besides 0 and > max.
const WEAK_PASSCODES = new Set([
  11111111, 22222222, 33333333, 44444444, 55555555, 66666666, 77777777, 88888888, 12345678,
  87654321,
])

export function isValidPasscode(passcode: number): boolean {
  return (
    Number.isInteger(passcode) &&
    passcode >= 1 &&
    passcode <= MAX_PASSCODE &&
    !WEAK_PASSCODES.has(passcode)
  )
}

function prf(
  secret: Uint8Array,
  deviceId: string,
  generation: number,
  purpose: string,
  counter: number,
): Buffer {
  const tail = Buffer.alloc(8)
  tail.writeUInt32BE(generation, 0)
  tail.writeUInt32BE(counter, 4)
  return createHmac('sha256', secret)
    .update(`${LABEL}\0${purpose}\0${deviceId}\0`)
    .update(tail)
    .digest()
}

/** The code for `deviceId`; a new `generation` gives an unrelated code. */
export function derivePairingCode(
  secret: Uint8Array,
  deviceId: string,
  generation: number,
): PairingCode {
  const discriminator =
    prf(secret, deviceId, generation, 'discriminator', 0).readUInt16BE(0) & 0xfff
  // Rejection sampling over 27-bit words keeps the passcode uniform; about one
  // word in four is refused, so the loop ends after the first block in practice.
  for (let counter = 0; ; counter++) {
    const block = prf(secret, deviceId, generation, 'passcode', counter)
    for (let i = 0; i < block.length; i += 4) {
      const passcode = block.readUInt32BE(i) & 0x07ffffff
      if (isValidPasscode(passcode)) return {passcode, discriminator}
    }
  }
}

/** The text the firmware reads from mik.sys `matter_code`. */
export function encodeProvisionedCode(code: PairingCode): string {
  return `${code.passcode} ${code.discriminator}`
}

// Verhoeff check digit, as the Matter spec prescribes for the manual code.
const D = [
  [0, 1, 2, 3, 4, 5, 6, 7, 8, 9],
  [1, 2, 3, 4, 0, 6, 7, 8, 9, 5],
  [2, 3, 4, 0, 1, 7, 8, 9, 5, 6],
  [3, 4, 0, 1, 2, 8, 9, 5, 6, 7],
  [4, 0, 1, 2, 3, 9, 5, 6, 7, 8],
  [5, 9, 8, 7, 6, 0, 4, 3, 2, 1],
  [6, 5, 9, 8, 7, 1, 0, 4, 3, 2],
  [7, 6, 5, 9, 8, 2, 1, 0, 4, 3],
  [8, 7, 6, 5, 9, 3, 2, 1, 0, 4],
  [9, 8, 7, 6, 5, 4, 3, 2, 1, 0],
]
const P = [
  [0, 1, 2, 3, 4, 5, 6, 7, 8, 9],
  [1, 5, 7, 6, 2, 8, 3, 0, 9, 4],
  [5, 8, 0, 3, 7, 9, 6, 1, 4, 2],
  [8, 9, 1, 6, 0, 4, 3, 5, 2, 7],
  [9, 4, 5, 3, 1, 2, 6, 8, 7, 0],
  [4, 2, 8, 6, 5, 7, 3, 9, 0, 1],
  [2, 7, 9, 3, 8, 0, 6, 4, 1, 5],
  [7, 0, 4, 6, 9, 1, 3, 2, 5, 8],
]
const INV = [0, 4, 3, 2, 1, 5, 6, 7, 8, 9]

function verhoeff(digits: string): number {
  let c = 0
  for (let i = 0; i < digits.length; i++) {
    const digit = Number(digits[digits.length - 1 - i])
    c = D[c]![P[(i + 1) % 8]![digit]!]!
  }
  return INV[c]!
}

/** The 11-digit manual pairing code (no vendor or product id). */
export function manualPairingCode({passcode, discriminator}: PairingCode): string {
  const short = discriminator >> 8
  const chunk1 = String(short >> 2)
  const chunk2 = String(((short & 0x3) << 14) | (passcode & 0x3fff)).padStart(5, '0')
  const chunk3 = String(passcode >> 14).padStart(4, '0')
  const digits = chunk1 + chunk2 + chunk3
  return digits + String(verhoeff(digits))
}

export interface QrOptions {
  vendorId: number
  productId: number
  /** Discovery capabilities: 1 SoftAP, 2 BLE, 4 on-network. */
  rendezvous: number
}

const BASE38 = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-.'

function base38(bytes: Uint8Array): string {
  let out = ''
  for (let i = 0; i < bytes.length; i += 3) {
    const n = Math.min(3, bytes.length - i)
    let value = 0
    for (let j = n - 1; j >= 0; j--) value = value * 256 + bytes[i + j]!
    const chars = n === 3 ? 5 : n === 2 ? 4 : 2
    for (let k = 0; k < chars; k++) {
      out += BASE38[value % 38]
      value = Math.floor(value / 38)
    }
  }
  return out
}

/** The `MT:` payload a QR code carries. */
export function qrPayload(code: PairingCode, options: QrOptions): string {
  // 88 bits, least significant first: version 3, vendor id 16, product id 16,
  // custom flow 2, rendezvous 8, discriminator 12, passcode 27, padding 4.
  const fields: Array<[number, number]> = [
    [0, 3],
    [options.vendorId, 16],
    [options.productId, 16],
    [0, 2],
    [options.rendezvous, 8],
    [code.discriminator, 12],
    [code.passcode, 27],
    [0, 4],
  ]
  const bytes = new Uint8Array(11)
  let bit = 0
  for (const [value, width] of fields) {
    for (let i = 0; i < width; i++, bit++) {
      if (Math.floor(value / 2 ** i) % 2 === 1) {
        bytes[bit >> 3] = (bytes[bit >> 3] ?? 0) | (1 << (bit & 7))
      }
    }
  }
  return `MT:${base38(bytes)}`
}
