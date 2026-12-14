#!/usr/bin/env node
/* eslint-disable no-console */
/**
 * Apply mikrojs-local QuickJS patches to the submodule working tree.
 *
 * Patches live in patches/*.patch and are applied idempotently: if
 * `git apply --reverse --check` succeeds the patch is already present.
 *
 * Repository only (not published). Run directly, it first syncs the submodule;
 * the root postinstall, quickjs.cmake and the release job run it.
 */
import {execFileSync} from 'node:child_process'
import {existsSync, readdirSync} from 'node:fs'
import {dirname, join} from 'node:path'
import {fileURLToPath} from 'node:url'

const __dirname = dirname(fileURLToPath(import.meta.url))
const qjsDir = join(__dirname, 'deps', 'quickjs')
const patchesDir = join(__dirname, 'patches')

export function applyPatches() {
  if (!existsSync(patchesDir)) return
  const files = readdirSync(patchesDir)
    .filter((f) => f.endsWith('.patch'))
    .sort()
  for (const f of files) {
    const patch = join(patchesDir, f)
    // Probe: is the patch already applied?
    try {
      execFileSync('git', ['apply', '--reverse', '--check', patch], {
        cwd: qjsDir,
        stdio: 'pipe',
      })
      continue // already applied
    } catch {
      // not applied — fall through
    }
    try {
      execFileSync('git', ['apply', patch], {cwd: qjsDir, stdio: 'inherit'})
      console.log(`@mikrojs/quickjs: applied patch ${f}`)
    } catch (err) {
      console.error(`@mikrojs/quickjs: failed to apply ${f}`, err.message)
      process.exit(1)
    }
  }
}

// Run directly: sync the submodule, then apply patches.
if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const repoRoot = join(__dirname, '..', '..', '..')
  // Sync only when the checkout moved: an unconditional sync would re-checkout
  // every run and wipe the applied patch series (and any local experiments).
  // --force because the applied patches count as local changes and would
  // otherwise block the checkout when a branch switch moves the pinned
  // commit; the patches are reapplied below, so discarding them is safe.
  const submodulePath = 'packages/@mikrojs/quickjs/deps/quickjs'
  let recordedCommit = ''
  let checkedOutCommit = ''
  try {
    recordedCommit = execFileSync('git', ['ls-tree', '--object-only', 'HEAD', submodulePath], {
      cwd: repoRoot,
      encoding: 'utf8',
    }).trim()
    checkedOutCommit = execFileSync('git', ['-C', qjsDir, 'rev-parse', 'HEAD'], {
      encoding: 'utf8',
    }).trim()
  } catch {
    // Submodule not checked out yet; the sync below initializes it.
  }
  try {
    if (!recordedCommit || recordedCommit !== checkedOutCommit) {
      execFileSync('git', ['submodule', 'update', '--init', '--force', submodulePath], {
        cwd: repoRoot,
        stdio: 'inherit',
      })
    }
  } catch {
    if (!existsSync(join(qjsDir, 'quickjs.c'))) {
      console.error(
        '@mikrojs/quickjs: Failed to initialize QuickJS submodule.\n' +
          `Run manually: git submodule update --init ${submodulePath}`,
      )
      process.exit(1)
    }
  }
  applyPatches()
}
