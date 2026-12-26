#!/usr/bin/env node
/* eslint-disable no-console */
// Check out the nanocbor submodule at its pinned commit. The root postinstall
// runs it next to @mikrojs/quickjs's apply-patches.js, so `pnpm install` gives
// every build and `pnpm check` both of the submodules they need.
import {spawnSync} from 'node:child_process'
import {existsSync} from 'node:fs'
import {dirname, join} from 'node:path'
import {fileURLToPath} from 'node:url'

const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..')
const submodulePath = 'packages/@mikrojs/native/deps/nanocbor'

const {status} = spawnSync('git', ['submodule', 'update', '--init', submodulePath], {
  cwd: repoRoot,
  stdio: 'inherit',
})
if (status !== 0) {
  const retry = `Run: git submodule update --init ${submodulePath}`
  if (!existsSync(join(repoRoot, submodulePath, 'src', 'encoder.c'))) {
    console.error(`Failed to check out nanocbor. ${retry}`)
    process.exit(1)
  }
  // Not fatal: an install without git or offline can still build with the checkout it has.
  console.warn(`Could not update nanocbor, so it may not be at the pinned commit. ${retry}`)
}
