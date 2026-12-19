/**
 * The Matter operations behind `mikro matter` and the console's `/matter`.
 */
import {firstValueFrom} from 'rxjs'
import {renderSVG, renderUnicodeCompact} from 'uqr'

import {describeError} from './errorMessage.ts'
import {
  derivePairingCode,
  encodeProvisionedCode,
  manualPairingCode,
  qrPayload,
} from './matterCode.ts'
import {
  type MatterSecrets,
  matterSecretsPath,
  MatterSecretsVersionError,
  newMatterSecrets,
  readMatterSecrets,
  updateMatterSecrets,
} from './matterSecret.ts'
import type {ReadyEvent, ReplSession} from './session.ts'

export type MatterResult<T> = {ok: true; value: T} | {ok: false; error: string; fix?: string}

export interface MatterCodeInfo {
  deviceId: string
  generation: number
  manualCode: string
  qrCode: string
}

export type MatterSession = Pick<ReplSession, 'kv' | 'awaitReady$' | 'matterDecommission'>

/** The mik.sys key the firmware reads the code from. */
const CODE_KV = 'matter_code'

// What the stock Matter image uses: the SDK's test vendor and product ids, and
// discovery over BLE and the network. The manual code depends on none of these.
const QR_OPTIONS = {vendorId: 0xfff1, productId: 0x8000, rendezvous: 2 | 4}

const PROVISION_FIX = 'Run `mikro matter provision` with the device connected'

function codeInfo(secrets: MatterSecrets, deviceId: string, generation: number): MatterCodeInfo {
  const code = derivePairingCode(secrets.secret, deviceId, generation)
  return {
    deviceId,
    generation,
    manualCode: manualPairingCode(code),
    qrCode: qrPayload(code, QR_OPTIONS),
  }
}

// Error correction level M, and a two-module quiet zone (the QR standard asks
// for four) to keep the code small in a terminal.
const QR_RENDER = {ecc: 'M', border: 2} as const

export function formatCodeInfo(info: MatterCodeInfo): string {
  const m = info.manualCode
  return [
    renderUnicodeCompact(info.qrCode, QR_RENDER),
    `Device:      ${info.deviceId}`,
    `Manual code: ${m.slice(0, 4)}-${m.slice(4, 7)}-${m.slice(7)}`,
    `QR payload:  ${info.qrCode}`,
  ].join('\n')
}

/** The QR code as an SVG document, with the quiet zone the QR standard asks for. */
export function qrCodeSvg(info: MatterCodeInfo): string {
  return renderSVG(info.qrCode, {ecc: 'M', border: 4})
}

function loadSecrets(): MatterResult<MatterSecrets | undefined> {
  try {
    return {ok: true, value: readMatterSecrets()}
  } catch (err) {
    if (err instanceof MatterSecretsVersionError) {
      return {ok: false, error: err.message, fix: 'Update mikro'}
    }
    return {
      ok: false,
      error: describeError(err),
      fix: `Fix or remove ${matterSecretsPath()}, then run \`mikro matter provision\` with the device connected`,
    }
  }
}

/** The code this computer gave a device, without a connection. */
export function provisionedCode(deviceId: string): MatterResult<MatterCodeInfo> {
  const loaded = loadSecrets()
  if (!loaded.ok) return loaded
  const secrets = loaded.value
  if (secrets === undefined) {
    return {
      ok: false,
      error: `No Matter secret on this computer (${matterSecretsPath()})`,
      fix: PROVISION_FIX,
    }
  }
  const generation = secrets.devices[deviceId]
  if (generation === undefined) {
    return {ok: false, error: `This computer has not provisioned ${deviceId}`, fix: PROVISION_FIX}
  }
  return {ok: true, value: codeInfo(secrets, deviceId, generation)}
}

export function deviceIdOf(ready: ReadyEvent): MatterResult<string> {
  if (ready.id === null) {
    return {
      ok: false,
      error: 'The device reported no id',
      fix: 'Reconnect the device or flash current firmware with `mikro flash --features matter`',
    }
  }
  return {ok: true, value: ready.id}
}

// Protocol revision 3 is the first whose Matter firmware reads the provisioned
// code and answers the decommission command.
const MATTER_PROTOCOL_REV = 3

function checkMatterFirmware(ready: ReadyEvent): MatterResult<undefined> {
  if (ready.features === undefined || !ready.features.includes('matter')) {
    return {
      ok: false,
      error: "This device's firmware does not include Matter",
      fix: 'Flash the Matter image with `mikro flash --features matter`',
    }
  }
  if ((ready.protocolRev ?? 0) < MATTER_PROTOCOL_REV) {
    return {
      ok: false,
      error: "This device's firmware cannot keep a pairing code from mikro",
      fix: 'Flash current firmware with `mikro flash --features matter`',
    }
  }
  return {ok: true, value: undefined}
}

/** What this computer knows about the device's code, for a bare `/matter`. */
export function matterStatus(ready: ReadyEvent): string {
  const id = deviceIdOf(ready)
  if (!id.ok) return `${id.error}. ${id.fix}`
  const firmware = checkMatterFirmware(ready)
  if (!firmware.ok) return `${firmware.error}. ${firmware.fix}`
  const loaded = loadSecrets()
  if (!loaded.ok) return `${loaded.error}\n${loaded.fix}`
  const generation = loaded.value?.devices[id.value]
  if (loaded.value === undefined || generation === undefined) {
    return `This computer has not provisioned ${id.value}. Run /matter provision to give the device a pairing code that stays the same after matter.decommission().`
  }
  return formatCodeInfo(codeInfo(loaded.value, id.value, generation))
}

/** Write the device's pairing code (or a new generation when `rotate` is true)
 *  and restart the device so the firmware loads the code. */
export async function provisionDevice(
  session: MatterSession,
  ready: ReadyEvent,
  rotate: boolean,
  restart: () => void,
): Promise<MatterResult<MatterCodeInfo>> {
  const id = deviceIdOf(ready)
  if (!id.ok) return id
  const deviceId = id.value
  const firmware = checkMatterFirmware(ready)
  if (!firmware.ok) return firmware
  const loaded = loadSecrets()
  if (!loaded.ok) return loaded

  // The host file first: a device holding a code derived from a secret that
  // was never saved could not have its code shown again.
  const after = await updateMatterSecrets((current) => {
    const base = current ?? newMatterSecrets()
    const previous = base.devices[deviceId]
    const next = previous === undefined ? 0 : previous + (rotate ? 1 : 0)
    return {secret: base.secret, devices: {...base.devices, [deviceId]: next}}
  })
  const generation = after.devices[deviceId]!
  const code = derivePairingCode(after.secret, deviceId, generation)
  try {
    await session.kv.set(CODE_KV, encodeProvisionedCode(code), 'sys')
  } catch (err) {
    // The host keeps the new generation: the device may have stored the code
    // before the error, and provision rewrites whatever is recorded.
    return {
      ok: false,
      error: `Could not write the code to the device: ${describeError(err)}`,
      fix: 'Run `mikro matter provision` to try again',
    }
  }
  // The firmware reads the code when Matter starts. Waiting for the device to
  // answer again also gets the restart frame out before the caller closes.
  restart()
  try {
    await firstValueFrom(session.awaitReady$())
  } catch (err) {
    return {
      ok: false,
      error: `The device took the code but did not answer after the restart: ${describeError(err)}`,
      fix: 'Run `mikro matter code` to see the code',
    }
  }
  return {ok: true, value: codeInfo(after, deviceId, generation)}
}

/** Remove the device from every home, as matter.decommission() does. The
 *  device restarts by itself seconds after this resolves. */
export async function decommissionDevice(
  session: MatterSession,
  ready: ReadyEvent,
): Promise<MatterResult<string>> {
  const id = deviceIdOf(ready)
  if (!id.ok) return id
  const firmware = checkMatterFirmware(ready)
  if (!firmware.ok) return firmware
  let outcome: 'done' | 'not-started'
  try {
    outcome = await session.matterDecommission()
  } catch (err) {
    return {
      ok: false,
      error: describeError(err),
      fix: 'Try again, or erase the device with `mikro erase`, run `mikro flash --features matter` and `mikro matter provision`, and deploy the app again',
    }
  }
  if (outcome === 'not-started') {
    return {
      ok: false,
      error:
        'Matter is not running on the device: the app has not called matter.start(), matter.start() has not finished, or it failed',
      fix: 'Try again once the app has started Matter. To reset a device whose app cannot start Matter, erase the device with `mikro erase`, run `mikro flash --features matter` and `mikro matter provision`, and deploy the app again',
    }
  }
  return {ok: true, value: id.value}
}
