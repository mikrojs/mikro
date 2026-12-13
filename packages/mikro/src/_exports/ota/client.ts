// Pure-types entry for `mikro/ota/client`. Runtime values are provided by the
// runtime's C module (src/modules.cpp, over native:mikro/ota_client). This file
// declares the shapes so TypeScript and host tooling can see them without
// pulling in the on-device wiring.

import type {
  BeforeCheckResult,
  CheckError,
  CheckOptions,
  CheckResult,
  DeclineReason,
  NotEnrolledError,
  Teardown,
  Watcher,
  WatchOptions,
} from '@mikrojs/native/runtime/ota/types'
import type {Result} from '@mikrojs/native/runtime/result/types'

/**
 * One-shot update check for wake-cycle apps: check in with the registry,
 * confirm the running trial, and download + stage any offered build. Never
 * restarts: on `{status: 'staged'}` the app calls `restart()` once its
 * in-flight work is done. Connectivity is the app's business: call this with
 * the network already up.
 */
export declare function check(options?: CheckOptions): Promise<CheckResult>

/**
 * Periodic update checks for always-on apps: a detached background loop that
 * checks on a jittered cadence, retries sooner after failures, and restarts
 * the device after staging a build. Use `beforeCheck` to bring the network up
 * per round (its returned teardown runs after the round). Do not combine with
 * `check()`: the two modes are alternatives, one per app.
 *
 * Returns the watcher as a Result: an un-enrolled device gets an
 * `err({name: 'NotEnrolled'})` and no loop is started.
 */
export declare function watch(options?: WatchOptions): Result<Watcher, NotEnrolledError>

export type {
  BeforeCheckResult,
  CheckError,
  CheckOptions,
  CheckResult,
  DeclineReason,
  NotEnrolledError,
  Teardown,
  Watcher,
  WatchOptions,
}
