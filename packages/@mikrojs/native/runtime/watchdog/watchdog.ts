import {feed} from 'native:mikro/watchdog'

import type {Watchdog} from './types.ts'

export type {Watchdog} from './types.ts'

export const watchdog: Watchdog = {feed}
