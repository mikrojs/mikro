/* eslint-disable no-console */
import {spawnSync} from 'node:child_process'
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {dirname, join} from 'node:path'
import {setTimeout as sleep} from 'node:timers/promises'
import {fileURLToPath} from 'node:url'

import {command, constant, message} from '@optique/core'
import {object} from '@optique/core/constructs'
import type {InferValue} from '@optique/core/parser'
import {option} from '@optique/core/primitives'
import {string} from '@optique/core/valueparser'
import semver from 'semver'

import {holdingTagFor} from '../util/constants.ts'
import {notInstallableReason as registryReason, readDistTags} from '../util/registry.ts'
import {stripBuildMetadata} from '../util/version.ts'
import {getPublishablePackages} from '../util/workspace.ts'

export const args = command(
  'promote',
  object({
    action: constant('promote' as const),
    tag: option('--tag', string({metavar: 'DIST_TAG'}), {
      description: message`npm dist-tag to move (latest, next, canary, pr-N)`,
    }),
    version: option('--version', string({metavar: 'VERSION'}), {
      description: message`Version that \`releaser publish\` published`,
    }),
  }),
  {
    description: message`Wait until every package at <version> is installable and installs together, then move <tag> to them and drop pending-<tag>; a release moves next too`,
  },
)

type PromoteArgs = InferValue<typeof args>

const TIMEOUT_MS = 60 * 60_000
const POLL_MS = 15_000

// The pinned npm: it moves dist-tags with OIDC, which pnpm cannot.
const npmManifestPath = fileURLToPath(import.meta.resolve('npm/package.json'))
const npmManifest = JSON.parse(readFileSync(npmManifestPath, 'utf8')) as {bin: {npm: string}}
const NPM_CLI = join(dirname(npmManifestPath), npmManifest.bin.npm)

interface Spec {
  name: string
  version: string
}

// No npm token (OIDC only) and no stdin, so an OTP prompt fails instead of hanging.
function exec(cmd: string, argv: string[], cwd?: string): void {
  console.error(`$ ${cmd} ${argv.join(' ')}`)
  const {NPM_TOKEN: _npm, NODE_AUTH_TOKEN: _node, ...env} = process.env
  const r = spawnSync(cmd, argv, {cwd, env, stdio: ['ignore', 'inherit', 'inherit']})
  if (r.status !== 0) throw new Error(`${cmd} exited with ${r.status ?? r.signal}`)
}

const npm = (argv: string[]): void => exec(process.execPath, [NPM_CLI, ...argv])

// Injectable for tests.
export interface Registry {
  notInstallableReason: (name: string, version: string) => Promise<string | undefined>
  readDistTags: (name: string) => Promise<Record<string, string>>
  npm: (argv: string[]) => void
}

const registry: Registry = {notInstallableReason: registryReason, readDistTags, npm}

export async function waitUntilInstallable(
  specs: Spec[],
  deadline: number,
  reg: Pick<Registry, 'notInstallableReason'> = registry,
  pollMs = POLL_MS,
): Promise<void> {
  const lastReason = new Map<string, string>()
  let pending = specs
  let done = 0
  for (;;) {
    const reasons = await Promise.all(
      pending.map((s) => reg.notInstallableReason(s.name, s.version)),
    )
    const doneBefore = done
    pending = pending.filter((s, i) => {
      const label = `${s.name}@${s.version}`
      const reason = reasons[i]
      if (reason === undefined) {
        console.error(`[releaser] (${++done}/${specs.length}) ${label} is installable`)
        return false
      }
      if (lastReason.get(label) !== reason) console.error(`[releaser] ${label}: ${reason}`)
      lastReason.set(label, reason)
      return true
    })
    if (pending.length === 0) return
    if (done > doneBefore) {
      console.error(`[releaser] waiting for ${pending.map((s) => s.name).join(', ')}`)
    }
    if (Date.now() >= deadline) {
      const names = pending.map((s) => `${s.name}@${s.version}`).join(', ')
      throw new Error(`Not installable after ${TIMEOUT_MS / 60_000} min: ${names}`)
    }
    await sleep(pollMs)
  }
}

// Install into the project in `dir`, as a user would. True on success. The
// store is kept between attempts; the metadata cache isn't, so each attempt
// sees what the registry serves now.
function installsCleanly(dir: string, attempt: number): boolean {
  const argv = [
    'install',
    '--no-frozen-lockfile',
    '--ignore-scripts',
    '--config.minimum-release-age=0',
    `--store-dir=${join(dir, 'store')}`,
    `--config.cache-dir=${join(dir, `cache-${attempt}`)}`,
    '--reporter=append-only',
  ]
  console.error(`$ pnpm ${argv.join(' ')}`)
  const {NPM_TOKEN: _npm, NODE_AUTH_TOKEN: _node, ...env} = process.env
  const r = spawnSync('pnpm', argv, {cwd: dir, env, stdio: ['ignore', 'inherit', 'inherit']})
  return r.status === 0
}

// Install the release into an empty project. pnpm may read cached metadata that
// doesn't list the new versions yet, so retry until the deadline.
async function waitUntilInstallsCleanly(specs: Spec[], deadline: number): Promise<void> {
  const dir = mkdtempSync(join(tmpdir(), 'releaser-install-check-'))
  const dependencies = Object.fromEntries(specs.map((s) => [s.name, s.version]))
  writeFileSync(
    join(dir, 'package.json'),
    `${JSON.stringify({name: 'install-check', private: true, dependencies}, null, 2)}\n`,
  )
  try {
    for (let attempt = 1; !installsCleanly(dir, attempt); attempt++) {
      if (Date.now() >= deadline) {
        throw new Error(
          `The release doesn't install from the registry after ${TIMEOUT_MS / 60_000} min`,
        )
      }
      console.error('[releaser] clean install failed; retrying')
      await sleep(POLL_MS)
    }
  } finally {
    rmSync(dir, {recursive: true, force: true})
  }
  console.error(`[releaser] ${specs.length} packages install together from the registry`)
}

interface TaggedSpec extends Spec {
  current: string | undefined
}

// Prereleases end in their build time (yyyymmddHHMMSS). Compare those: a newer
// preview can have a lower version (a reworded commit, an older branch).
const BUILD_TIME = /\.(\d{14})$/

function isNewer(a: string, b: string): boolean {
  const timeA = BUILD_TIME.exec(a)?.[1]
  const timeB = BUILD_TIME.exec(b)?.[1]
  return timeA !== undefined && timeB !== undefined ? timeA > timeB : semver.gt(a, b)
}

// Specs whose tag is already on a newer release, e.g. a slower or re-run older one.
export function newerTagged(specs: TaggedSpec[]): TaggedSpec[] {
  return specs.filter((s) => s.current !== undefined && isNewer(s.current, s.version))
}

// Checks every package before moving any tag; re-runs skip what is done.
export async function moveTags(
  specs: Spec[],
  tag: string,
  reg: Pick<Registry, 'readDistTags' | 'npm'> = registry,
): Promise<void> {
  const holdingTag = holdingTagFor(tag)
  const tagsByName = new Map(
    await Promise.all(specs.map(async (s) => [s.name, await reg.readDistTags(s.name)] as const)),
  )
  const newer = newerTagged(specs.map((s) => ({...s, current: tagsByName.get(s.name)?.[tag]})))
  if (newer.length > 0) {
    const lines = newer.map((s) => `  ${s.name}: ${tag} is ${s.current}, not ${s.version}`)
    throw new Error(`Refusing to move ${tag} to an older release:\n${lines.join('\n')}`)
  }
  for (const {name, version} of specs) {
    if (tagsByName.get(name)?.[tag] === version) {
      console.error(`[releaser] ${name}@${version} is already on ${tag}`)
      continue
    }
    reg.npm(['dist-tag', 'add', `${name}@${version}`, tag])
  }
  // Only after every tag moved, so a failed move leaves the holding tags in place.
  for (const {name, version} of specs) {
    // Re-read: `dist-tag rm` removes the tag wherever it now points.
    if ((await reg.readDistTags(name))[holdingTag] === version) {
      reg.npm(['dist-tag', 'rm', name, holdingTag])
    }
  }
}

// A release moves `next` too, so it never trails `latest`. A preview newer than
// the release (the next release's) keeps it.
export async function moveNextToRelease(
  specs: Spec[],
  reg: Pick<Registry, 'readDistTags' | 'npm'> = registry,
): Promise<void> {
  for (const {name, version} of specs) {
    const current = (await reg.readDistTags(name)).next
    if (current !== undefined && semver.gte(current, version)) {
      console.error(`[releaser] ${name}: next is ${current}, leaving it`)
      continue
    }
    reg.npm(['dist-tag', 'add', `${name}@${version}`, 'next'])
  }
}

export async function run(opts: PromoteArgs): Promise<void> {
  holdingTagFor(opts.tag) // fail fast on a holding tag
  const version = stripBuildMetadata(opts.version)
  if (!semver.valid(version)) throw new Error(`Invalid version: ${opts.version}`)
  const specs = getPublishablePackages().map((pkg) => ({name: pkg.name, version}))
  if (specs.length === 0) throw new Error('No publishable packages found')

  console.error(`[releaser] promoting ${specs.length} packages at ${version} to ${opts.tag}`)
  const deadline = Date.now() + TIMEOUT_MS
  await waitUntilInstallable(specs, deadline)
  await waitUntilInstallsCleanly(specs, deadline)
  await moveTags(specs, opts.tag)
  console.error(`[releaser] ${opts.tag} is on ${version}`)
  if (opts.tag === 'latest') await moveNextToRelease(specs)
}
