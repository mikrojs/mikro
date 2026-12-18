#!/usr/bin/env node
import {spawn} from 'node:child_process'
import {existsSync} from 'node:fs'
import {join} from 'node:path'
import {pathToFileURL} from 'node:url'

const source = join(import.meta.dirname, '../src/cli/cli.ts')

// A published mikro has no src, and may be started where the variable is set
if (process.env.MIKROJS_WORKSPACE === '1' && existsSync(source)) {
  // Pass node flags via NODE_OPTIONS instead of CLI args so any node subprocess
  // we spawn later (notably simProcess via createSimTransport) inherits tsx
  // loading without each spawn site having to special-case workspace mode.
  // The stripTypeScriptTypes ExperimentalWarning is handled precisely by
  // suppressStripTypesWarning.ts (imported in cli.ts and simProcess.ts), so we
  // don't blanket-disable ExperimentalWarning here and keep other ones visible.
  const nodeOptions = [
    process.env.NODE_OPTIONS ?? '',
    '--conditions=development',
    `--import=${import.meta.resolve('tsx')}`,
  ]
    .filter(Boolean)
    .join(' ')
  spawn(process.execPath, [source, ...process.argv.slice(2)], {
    stdio: 'inherit',
    env: {
      ...process.env,
      NODE_OPTIONS: nodeOptions,
      TSX_TSCONFIG_PATH: join(import.meta.dirname, '../tsconfig.json'),
    },
  }).on('exit', (code, signal) => process.exit(code ?? (signal ? 1 : 0)))
} else {
  // A global mikro runs the project's own mikro when there is one
  const {projectMikro} = await import('../dist/cli/lib/globalInstall.js')
  const project = projectMikro(join(import.meta.dirname, '..'))
  if (project === undefined) {
    await import('../dist/cli/cli.js')
  } else {
    process.argv[1] = project
    await import(pathToFileURL(project).href)
  }
}
