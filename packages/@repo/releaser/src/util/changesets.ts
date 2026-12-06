import {readdirSync, readFileSync} from 'node:fs'
import {join} from 'node:path'

import {git, MONOREPO_ROOT} from './repo.ts'

const DIR = join(MONOREPO_ROOT, '.changeset')

// Release notes from `.changeset/*.md`, keyed by the hash of the commit that
// added each file (the squash merge of its PR). Uncommitted files are left out.
export function readChangesetNotes(): Map<string, string[]> {
  const notes = new Map<string, string[]>()
  for (const file of readdirSync(DIR)) {
    if (!file.endsWith('.md') || file === 'README.md') continue
    const text = readFileSync(join(DIR, file), 'utf-8').trim()
    const hash = git(`git log --diff-filter=A --format=%H -1 -- .changeset/${file}`)
    if (!text || !hash) continue
    notes.set(hash, [...(notes.get(hash) ?? []), text])
  }
  return notes
}
