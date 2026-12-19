/* eslint-disable no-console */
import {writeFileSync} from 'node:fs'
import readline from 'node:readline/promises'

import type {InferValue} from '@optique/core/parser'
import {firstValueFrom} from 'rxjs'

import {agentError, agentResult, isAgentMode} from '../lib/agent.ts'
import {describeError} from '../lib/errorMessage.ts'
import {
  decommissionDevice,
  deviceIdOf,
  formatCodeInfo,
  type MatterCodeInfo,
  type MatterResult,
  provisionDevice,
  provisionedCode,
  qrCodeSvg,
} from '../lib/matterOps.ts'
import {openSession} from '../lib/serial/openSession.ts'
import type {args} from './matter.args.ts'

type Args = InferValue<typeof args>

export async function run(config: Args): Promise<void> {
  const sub = config.sub
  const json = sub.json === true || isAgentMode(sub.agent)
  const label = `matter ${sub.subcommand}`
  let session: {close(): void} | undefined
  const fail = (msg: string, fix?: string): never => {
    session?.close()
    if (json) {
      agentError(label, msg, fix === undefined ? undefined : {fix})
    } else {
      console.error(`Error: ${msg}`)
      if (fix !== undefined) console.error(fix)
    }
    process.exit(1)
  }
  const unwrap = <T>(result: MatterResult<T>): T =>
    result.ok ? result.value : fail(result.error, result.fix)
  const show = (info: MatterCodeInfo): void => {
    const svg = sub.subcommand === 'decommission' ? undefined : sub.svg
    // The code first: provision and rotate have changed the device by now.
    if (!json) console.log(formatCodeInfo(info))
    if (svg !== undefined) {
      try {
        writeFileSync(svg, qrCodeSvg(info))
      } catch (err) {
        fail(
          `Could not write ${svg}: ${describeError(err)}`,
          'Check that the target folder exists and is writable, then run `mikro matter code --svg FILE`',
        )
      }
    }
    if (json) {
      agentResult(label, svg === undefined ? {...info} : {...info, svg})
      return
    }
    if (svg !== undefined) console.log(`Wrote the QR code to ${svg}`)
  }

  if (sub.subcommand === 'decommission' && sub.yes !== true) {
    if (json || !process.stdin.isTTY) {
      return fail(
        'Decommissioning needs confirmation',
        'Run `mikro matter decommission -y` to confirm',
      )
    }
    const rl = readline.createInterface({input: process.stdin, output: process.stderr})
    try {
      console.error('This removes the device from every home and restarts the device.')
      if ((await rl.question('Continue? (y/N) ')).toLowerCase() !== 'y') return
    } finally {
      rl.close()
    }
  }

  if (sub.subcommand === 'code' && sub.device !== undefined) {
    // Device ids are lowercase Crockford Base32.
    show(unwrap(provisionedCode(sub.device.trim().toLowerCase())))
    return
  }

  try {
    const handles = await openSession({port: sub.port, compat: 'enforce'})
    session = handles
    try {
      const ready = await firstValueFrom(handles.session.awaitReady$())
      if (sub.subcommand === 'code') {
        show(unwrap(provisionedCode(unwrap(deviceIdOf(ready)))))
        return
      }
      if (sub.subcommand === 'decommission') {
        const deviceId = unwrap(await decommissionDevice(handles.session, ready))
        if (json) {
          agentResult(label, {deviceId})
        } else {
          console.log(
            `${deviceId} is leaving every home and will restart in a few seconds. A provisioned pairing code stays the same.`,
          )
        }
        return
      }
      const info = unwrap(
        await provisionDevice(handles.session, ready, sub.subcommand === 'rotate', () =>
          handles.session.restart(),
        ),
      )
      show(info)
      if (!json) {
        console.log(
          'The device restarted with this pairing code. Homes the device already belongs to stay paired.',
        )
      }
    } finally {
      handles.close()
    }
  } catch (err) {
    fail(describeError(err))
  }
}
