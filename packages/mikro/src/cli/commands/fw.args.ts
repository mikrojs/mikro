import {command, constant, message, or} from '@optique/core'
import {object} from '@optique/core/constructs'

import {args as buildArgs} from './fw/build.args.ts'
import {args as checkArgs} from './fw/check.args.ts'
import {args as listArgs} from './fw/list.args.ts'
import {args as packArgs} from './fw/pack.args.ts'

export const args = command(
  'fw',
  object({
    action: constant('fw'),
    sub: or(packArgs, buildArgs, checkArgs, listArgs),
  }),
  {description: message`Build, pack, check and list board images and custom firmware builds`},
)
