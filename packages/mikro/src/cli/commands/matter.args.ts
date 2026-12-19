import {command, constant, message, optional} from '@optique/core'
import {object, or} from '@optique/core/constructs'
import {flag, option} from '@optique/core/primitives'
import {string} from '@optique/core/valueparser'

import {port} from '../lib/portValueParser.ts'

const jsonFlag = optional(flag('--json', {description: message`Output as JSON`}))
const agentFlag = optional(flag('--agent', {description: message`Output as JSON (agent mode)`}))
const svgOption = optional(
  option('--svg', string({metavar: 'FILE'}), {
    description: message`Also write the QR code to FILE as SVG`,
  }),
)
const portOption = optional(
  option('-p', '--port', port(), {
    description: message`Device to act on (path, serial, or name). Defaults to the only connected device.`,
  }),
)

const codeArgs = command(
  'code',
  object({
    subcommand: constant('code' as const),
    device: optional(
      option('--device', string({metavar: 'ID'}), {
        description: message`Device ID to show the pairing code for, without a connection`,
      }),
    ),
    port: portOption,
    svg: svgOption,
    json: jsonFlag,
    agent: agentFlag,
  }),
  {description: message`Show the pairing code of a device this computer provisioned`},
)

const provisionArgs = command(
  'provision',
  object({
    subcommand: constant('provision' as const),
    port: portOption,
    svg: svgOption,
    json: jsonFlag,
    agent: agentFlag,
  }),
  {
    description: message`Write a pairing code to the device (reusing the previous code from this computer, if any)`,
  },
)

const rotateArgs = command(
  'rotate',
  object({
    subcommand: constant('rotate' as const),
    port: portOption,
    svg: svgOption,
    json: jsonFlag,
    agent: agentFlag,
  }),
  {description: message`Give the device a new pairing code`},
)

const decommissionArgs = command(
  'decommission',
  object({
    subcommand: constant('decommission' as const),
    port: portOption,
    yes: optional(flag('-y', '--yes', {description: message`Skip confirmation prompt`})),
    json: jsonFlag,
    agent: agentFlag,
  }),
  {
    description: message`Remove the device from every home and restart the device, as matter.decommission() does`,
  },
)

export const args = command(
  'matter',
  object({
    action: constant('matter'),
    sub: or(codeArgs, provisionArgs, rotateArgs, decommissionArgs),
  }),
  {description: message`Matter pairing codes and decommissioning`},
)
