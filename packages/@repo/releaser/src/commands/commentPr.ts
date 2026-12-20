/* eslint-disable no-console */
import {command, constant, message} from '@optique/core'
import {object} from '@optique/core/constructs'
import type {InferValue} from '@optique/core/parser'
import {option} from '@optique/core/primitives'
import {integer, string} from '@optique/core/valueparser'

import {octokit, repoSlug} from '../util/octokit.ts'

const MARKER = '<!-- releaser:preview -->'

export const args = command(
  'comment-pr',
  object({
    action: constant('comment-pr' as const),
    pr: option('--pr', integer({metavar: 'N'}), {description: message`Pull request number`}),
    version: option('--version', string({metavar: 'VERSION'}), {
      description: message`Published version (e.g. 0.2.0-pr-121.20260426T120000+abc1234)`,
    }),
  }),
  {description: message`Upsert a sticky preview-published comment on a PR`},
)

type CommentArgs = InferValue<typeof args>

// Exact versions, not the dist-tag: pnpm caches `dlx` installs by spec for a day, and
// pnpm 11 resolves a tag younger than minimumReleaseAge to an older version.
function body(version: string): string {
  return [
    MARKER,
    '',
    `🚀 Preview published: \`v${version}\``,
    '',
    'Create a new project:',
    '',
    '```sh',
    `pnpm create mikro@${version}`,
    '```',
    '',
    'Upgrade an existing project:',
    '',
    '```sh',
    `pnpm add mikro@${version}`,
    '```',
  ].join('\n')
}

export async function run(opts: CommentArgs): Promise<void> {
  const {owner, repo} = repoSlug()
  const gh = octokit()

  const {data: comments} = await gh.issues.listComments({
    owner,
    repo,
    issue_number: opts.pr,
    per_page: 100,
  })
  const existing = comments.find((c) => c.body?.startsWith(MARKER))

  const text = body(opts.version)
  if (existing) {
    if (existing.body === text) {
      console.error(`Sticky preview comment already up to date on PR #${opts.pr}`)
      return
    }
    await gh.issues.updateComment({owner, repo, comment_id: existing.id, body: text})
    console.error(`Updated sticky preview comment on PR #${opts.pr}`)
  } else {
    await gh.issues.createComment({owner, repo, issue_number: opts.pr, body: text})
    console.error(`Created sticky preview comment on PR #${opts.pr}`)
  }
}
