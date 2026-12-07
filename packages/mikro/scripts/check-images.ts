/* eslint-disable no-console */
// Before `pnpm publish`: `mikro fw check`, and every generic image built with
// this very version and archived (scripts/archive-images.ts), so images left
// from a local build can't ship, nor the binaries themselves. The release
// builds them into dist-fw/. Bypass with MIKROJS_SKIP_PREBUILD_CHECK=1 when
// publishing without them on purpose (e.g. a local pack test).
import {spawnSync} from 'node:child_process'
import {readFileSync} from 'node:fs'
import {join} from 'node:path'

import {loadBoards, readFirmwareJson} from '@mikrojs/firmware/boards'

if (process.env.MIKROJS_SKIP_PREBUILD_CHECK === '1') process.exit(0)

const packageDir = join(import.meta.dirname, '..')
const check = spawnSync(process.execPath, [join(packageDir, 'bin', 'mikrojs.js'), 'fw', 'check'], {
  stdio: 'inherit',
  cwd: packageDir,
})
if (check.status !== 0) {
  console.error('\nSet MIKROJS_SKIP_PREBUILD_CHECK=1 to publish anyway (e.g. a local pack test).')
  process.exit(check.status ?? 1)
}

const {version} = JSON.parse(readFileSync(join(packageDir, 'package.json'), 'utf8')) as {
  version: string
}
const problems: string[] = []
for (const board of loadBoards(packageDir).boards) {
  for (const image of [{name: 'full', dir: board.dir}, ...(board.images ?? [])]) {
    const read = readFirmwareJson(join(image.dir, 'firmware.json'))
    const built = read.ok ? read.value.version : read.message
    if (built !== version) problems.push(`${board.name} ${image.name}: built with ${built}`)
    if (read.ok && read.value.archive === undefined) {
      problems.push(`${board.name} ${image.name}: not archived (scripts/archive-images.ts)`)
    }
  }
}

if (problems.length > 0) {
  console.error(`mikro: refusing to publish ${version} with these images:`)
  for (const problem of problems) console.error(`  - ${problem}`)
  console.error('\nSet MIKROJS_SKIP_PREBUILD_CHECK=1 to publish anyway (e.g. a local pack test).')
  process.exit(1)
}
