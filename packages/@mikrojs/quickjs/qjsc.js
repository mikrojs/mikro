#!/usr/bin/env node
/* eslint-disable no-console */
/**
 * Build the qjsc bytecode compiler into bin/qjsc when a build needs it.
 * quickjs.cmake runs this when CMake configures, so installing the package
 * compiles nothing.
 *
 * Uses cc directly (no cmake dependency) since qjsc is just a few C files.
 * The stamp is a hash of the engine sources and the compiler flags: a qjsc
 * built from a different engine silently emits bytecode in the wrong format
 * (firmware builtins then fail with "invalid version"), so any change to the
 * sources, such as an engine bump or a patch, rebuilds it.
 */
import {execFileSync} from 'node:child_process'
import {createHash} from 'node:crypto'
import {existsSync, mkdirSync, readdirSync, readFileSync, renameSync, writeFileSync} from 'node:fs'
import {dirname, join} from 'node:path'

import {includePath as qjsDir, qjscPath} from './index.js'

const sources = [
  'quickjs.c',
  'dtoa.c',
  'libunicode.c',
  'libregexp.c',
  'quickjs-libc.c',
  'qjsc.c',
].map((f) => join(qjsDir, f))

if (!existsSync(sources[0])) {
  console.error(
    '@mikrojs/quickjs: QuickJS source is missing. In the Mikro.js repository, run: ' +
      'git submodule update --init packages/@mikrojs/quickjs/deps/quickjs',
  )
  process.exit(1)
}

const flags = ['-O2', '-D_GNU_SOURCE']

const hash = createHash('sha256')
hash.update(flags.join(' '))
for (const f of readdirSync(qjsDir)
  .filter((n) => n.endsWith('.c') || n.endsWith('.h'))
  .sort()) {
  hash.update(f)
  hash.update(readFileSync(join(qjsDir, f)))
}
const stamp = hash.digest('hex').slice(0, 16)

const stampFile = join(dirname(qjscPath), '.stamp')
if (
  existsSync(qjscPath) &&
  existsSync(stampFile) &&
  readFileSync(stampFile, 'utf8').trim() === stamp
) {
  process.exit(0)
}

console.log('@mikrojs/quickjs: building qjsc')
mkdirSync(dirname(qjscPath), {recursive: true})
const tmpPath = `${qjscPath}.${process.pid}.tmp`
try {
  execFileSync('cc', [...flags, '-I', qjsDir, '-o', tmpPath, ...sources, '-lm'], {
    stdio: 'inherit',
  })
} catch (error) {
  console.error(
    '@mikrojs/quickjs: could not build qjsc. It needs a C compiler (cc): the Xcode ' +
      'Command Line Tools on macOS, gcc or clang on Linux.',
    error,
  )
  process.exit(1)
}
// Rename into place so a configure running in parallel never sees half a binary.
renameSync(tmpPath, qjscPath)
writeFileSync(stampFile, stamp)
