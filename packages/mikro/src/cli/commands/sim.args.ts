import {command, constant} from '@optique/core'
import {object as objectConstruct, or as orConstruct} from '@optique/core/constructs'

import {args as cleanArgs} from './sim/clean.args.ts'
import {args as deployArgs} from './sim/deploy.args.ts'
import {args as devArgs} from './sim/dev.args.ts'
import {args as envArgs} from './sim/env.args.ts'
import {args as profileArgs} from './sim/profile.args.ts'
import {args as replArgs} from './sim/repl.args.ts'
import {args as resetArgs} from './sim/reset.args.ts'
import {args as scaffoldArgs} from './sim/scaffold.args.ts'
import {args as testArgs} from './sim/test.args.ts'

export const args = command(
  'sim',
  objectConstruct({
    action: constant('sim'),
    sub: orConstruct(
      devArgs,
      deployArgs,
      replArgs,
      testArgs,
      envArgs,
      cleanArgs,
      resetArgs,
      profileArgs,
      scaffoldArgs,
    ),
  }),
)
