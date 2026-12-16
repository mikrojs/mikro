/* eslint-disable no-console */
import {spawnSync} from 'node:child_process'

import {command, constant, message, optional} from '@optique/core'
import {object} from '@optique/core/constructs'
import type {InferValue} from '@optique/core/parser'
import {flag, option} from '@optique/core/primitives'
import {string} from '@optique/core/valueparser'

import {holdingTagFor} from '../util/constants.ts'
import {isPublished} from '../util/registry.ts'
import {MONOREPO_ROOT} from '../util/repo.ts'
import {stripBuildMetadata} from '../util/version.ts'
import {getPublishablePackages, type PnpmPackage} from '../util/workspace.ts'

export const args = command(
  'publish',
  object({
    action: constant('publish' as const),
    tag: option('--tag', string({metavar: 'DIST_TAG'}), {
      description: message`npm dist-tag (latest, next, canary, pr-N)`,
    }),
    skipExisting: optional(
      flag('--skip-existing', {
        description: message`Skip packages already on npm at their current version instead of failing. Used by preview modes so re-triggering with no new commits is a no-op, not a workflow error.`,
      }),
    ),
    dryRun: optional(flag('--dry-run', {description: message`Pack tarballs but skip npm publish`})),
  }),
  {
    description: message`Publish all coordinated packages to npm under pending-<tag>; \`releaser promote\` moves <tag> to them`,
  },
)

type PublishArgs = InferValue<typeof args>

function spawn(cmd: string, args: string[]): number | null {
  console.error(`$ ${cmd} ${args.join(' ')}`)
  return spawnSync(cmd, args, {cwd: MONOREPO_ROOT, stdio: 'inherit'}).status
}

function exec(cmd: string, args: string[]): void {
  const status = spawn(cmd, args)
  if (status !== 0) {
    throw new Error(`${cmd} exited with status ${status}`)
  }
}

// npm refuses to publish a version it already has, even one it holds back for
// publish-time scanning and doesn't serve yet; say so, since a 403 alone doesn't.
export function publishFailedMessage(status: number | null, missing: string[]): string {
  const failed = `pnpm publish exited with status ${status}`
  if (missing.length === 0) return failed
  return [
    `${failed}. npm doesn't serve these versions yet: ${missing.join(', ')}.`,
    'If npm answered 403 for one of them, it already has the upload and is holding it for',
    'publish-time scanning, which can take up to 24 hours. Re-running now fails the same way:',
    'wait until npm serves it, then re-run the failed jobs (publish skips what npm serves).',
  ].join('\n')
}

// Build the same `--filter <name>` list that bump/changelog operate on.
// Avoids drift between which packages get version-bumped vs which get published.
function filtersFor(pkgs: PnpmPackage[]): string[] {
  return pkgs.flatMap((pkg) => ['--filter', pkg.name])
}

// Pure: given the candidate packages and (when --skip-existing) a registry
// predicate, return the subset to actually publish. Exported for tests.
// `published` is injected so the selection logic is testable without npm I/O.
export function selectPackagesToPublish(
  pkgs: PnpmPackage[],
  skipExisting: boolean,
  published: (name: string, version: string) => boolean,
): PnpmPackage[] {
  if (!skipExisting) return pkgs
  return pkgs.filter((pkg) => !published(pkg.name, pkg.version))
}

export async function run(opts: PublishArgs): Promise<void> {
  const holdingTag = holdingTagFor(opts.tag)
  const candidates = getPublishablePackages()
  if (candidates.length === 0) {
    throw new Error('No publishable packages found')
  }

  // --skip-existing: drop packages already on the registry at their current
  // version so re-running a partially failed publish (which reuses the plan
  // job's version) finishes the missing packages instead of failing the
  // workflow on a duplicate-publish error. Local versions carry `+sha` build
  // metadata that pnpm strips at publish, so the lookup must use the stripped
  // version — that's the string the registry knows. Resolve the registry
  // lookups up front so selectPackagesToPublish stays pure and sync.
  const onRegistry = new Set<string>()
  if (opts.skipExisting) {
    await Promise.all(
      candidates.map(async (pkg) => {
        if (await isPublished(pkg.name, stripBuildMetadata(pkg.version))) {
          onRegistry.add(`${pkg.name}@${pkg.version}`)
        }
      }),
    )
  }
  const pkgs = selectPackagesToPublish(candidates, opts.skipExisting === true, (name, version) =>
    onRegistry.has(`${name}@${version}`),
  )
  if (opts.skipExisting) {
    const skipped = candidates.length - pkgs.length
    if (skipped > 0) {
      console.error(
        `[releaser] --skip-existing: ${skipped}/${candidates.length} package(s) already published`,
      )
    }
    if (pkgs.length === 0) {
      console.error('[releaser] nothing to publish; all packages already at this version')
      return
    }
  }

  const filters = filtersFor(pkgs)

  if (opts.dryRun) {
    exec('pnpm', ['-r', ...filters, 'pack', '--pack-destination', '/tmp'])
    console.error(`[dry-run] Would publish ${pkgs.length} packages with --tag ${holdingTag}`)
    return
  }

  const status = spawn('pnpm', [
    '-r',
    ...filters,
    'publish',
    '--access',
    'public',
    '--no-git-checks',
    '--tag',
    holdingTag,
  ])
  if (status !== 0) {
    const versions = pkgs.map((pkg) => ({name: pkg.name, version: stripBuildMetadata(pkg.version)}))
    // A failed lookup counts as served, so it can't hide the publish failure.
    const served = await Promise.all(
      versions.map((v) => isPublished(v.name, v.version).catch(() => true)),
    )
    const missing = versions.filter((_, i) => !served[i]).map((v) => `${v.name}@${v.version}`)
    throw new Error(publishFailedMessage(status, missing))
  }
}
