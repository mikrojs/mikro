/* eslint-disable no-console */
import type {InferValue} from '@optique/core'
import figures from 'figures'

import {displayPath} from '../lib/displayPath.ts'
import {UserError} from '../lib/errorMessage.ts'
import {
  completionHint,
  dismissShimTip,
  installShim,
  shellInit,
  SHIM_VERSION,
  shimProblem,
} from '../lib/shellHelper.ts'
import type {args} from './shell.args.ts'

const green = (s: string) => `\x1b[32m${s}\x1b[0m`
const yellow = (s: string) => `\x1b[33m${s}\x1b[0m`
const indent = (s: string) => s.replaceAll('\n', '\n  ')

// async, so a UserError rejects into runCommand instead of throwing past it
export async function run(config: InferValue<typeof args>): Promise<void> {
  if (config.sub.subcommand === 'init') {
    // The shim answers this itself; this is for a run through npx or pn
    console.log(shellInit(config.sub.shell))
    return
  }

  if (config.sub.subcommand === 'dismiss') {
    dismissShimTip()
    console.error(
      `${green(figures.tick)} The tip is off. \`mikro shell install\` still installs the shell helper.`,
    )
    return
  }

  const result = installShim()
  const shown = displayPath(result.path)
  if (result.status === 'foreign') {
    throw new UserError(
      `${shown} exists and was not written by \`mikro shell install\`. Remove it and run this again.`,
    )
  }
  const problem = shimProblem(result.path)
  if (result.status === 'current') {
    console.error(`${green(figures.tick)} ${shown} is up to date`)
  } else if (result.status === 'updated') {
    console.error(`${green(figures.tick)} Updated ${shown} (v${result.from} to v${SHIM_VERSION})`)
  } else {
    console.error(`${green(figures.tick)} Installed ${shown}`)
    if (problem === undefined) console.error("  `mikro` now runs the current project's mikro.")
  }

  if (problem !== undefined) console.error(`${yellow(figures.warning)} ${indent(problem)}`)
  const hint = completionHint()
  if (hint !== undefined) console.error(`  ${indent(hint)}`)
}
