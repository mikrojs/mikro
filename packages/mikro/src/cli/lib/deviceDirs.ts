// Where the firmware keeps the deployed build and its own files, as JS fs paths.
// Mirrors MIK_APP_DIR and friends in @mikrojs/native's app_store.h. The simulator
// uses them all; a build deploy uploads to DEVICE_BUILD_UPLOAD.

/** The live build: package.json at its root. Relative fs paths resolve from it. */
export const DEVICE_APP_DIR = '/build'
/** The firmware's own files, read-only from JS like the build. */
const DEVICE_PRIVATE_DIR = '/.mikro'
/** Where a deploy or build install is staged before it replaces the build. */
export const DEVICE_STAGING_DIR = `${DEVICE_PRIVATE_DIR}/new`
/** The previous build, kept while a new one is swapped in. */
export const DEVICE_ROLLBACK_DIR = `${DEVICE_PRIVATE_DIR}/old`
/** Where a build deploy uploads its archive, and the deploy name it uses. */
export const DEVICE_BUILD_UPLOAD = `${DEVICE_PRIVATE_DIR}/upload.tgz`
