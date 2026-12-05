// Where the firmware keeps the deployed build, as JS fs paths. Mirrors
// MIK_APP_DIR and friends in @mikrojs/native's app_store.h. Only tooling that
// manages device storage names these (the simulator and `mikro clean`): deploy
// names, module names and import.meta paths do not depend on them.

/** The live build: package.json at its root. */
export const DEVICE_APP_DIR = '/.build'
/** Where a deploy or build install is staged before it replaces the build. */
export const DEVICE_STAGING_DIR = '/.build.new'
/** The previous build, kept while a new one is swapped in. */
export const DEVICE_ROLLBACK_DIR = '/.build.old'
/** Where a build deploy uploads its archive, and the deploy name it uses. */
export const DEVICE_BUILD_UPLOAD = '/.build.tgz'
