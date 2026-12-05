import type {InferValue} from '@optique/core/parser'

import type {args} from './ota.args.ts'
import * as enrollSub from './ota/enroll.ts'
import * as packSub from './ota/pack.ts'
import * as pushSub from './ota/push.ts'
import * as releaseSub from './ota/release.ts'
import * as setupSub from './ota/setup.ts'

type Args = InferValue<typeof args>

export async function run(config: Args): Promise<void> {
  const sub = config.sub
  switch (sub.subcommand) {
    case 'pack':
      await packSub.run(sub)
      break
    case 'push':
      await pushSub.run(sub)
      break
    case 'enroll':
      await enrollSub.run(sub)
      break
    case 'setup':
      await setupSub.run(sub)
      break
    case 'release':
      await releaseSub.run(sub)
      break
  }
}
