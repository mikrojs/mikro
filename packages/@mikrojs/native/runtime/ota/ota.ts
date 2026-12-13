// `mikro/ota` — the low-level update surface, for an app that talks to its own
// registry. The built-in client (`mikro/ota/client`) covers the ordinary case
// and does not go through here.
//
// Every member is the C policy (src/mik_ota_policy.cpp): the retry budget, the
// trial gates and the staging session all live there, so this module and the
// built-in client cannot disagree about the crash-loop latch they share.

import {
  applyOffer,
  bearer,
  config,
  confirm,
  decline,
  reconcile,
  registry,
  report,
  revert,
  settle,
} from 'native:mikro/ota_client'

import type {Ota, RegisteredConfig} from './types.ts'

const ota: Ota = {
  reconcile,
  applyOffer,
  confirm,
  revert,
  bearer,
  registry,
  /* The C reader (src/mik_ota_config.cpp): the manifest defaults with the
   * stored document spread over them, top level only. */
  config: config as <T = RegisteredConfig>() => T,
  decline,
  report,
  settle,
}

export {ota}
