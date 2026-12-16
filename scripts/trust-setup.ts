#!/usr/bin/env node --experimental-strip-types
/* eslint-disable no-console */
// Configure npm trusted publishing for every public workspace package so the
// only trusted publisher is REPO + WORKFLOW in ENVIRONMENT, allowed to publish
// and to manage dist-tags. Declarative: reads the current trust config, diffs
// against the desired state, prints the planned changes (add the desired GitHub
// relationship where missing, revoke any other / stale entries), and asks for
// confirmation before applying. Settings npm's CLI can't change (dist-tags, and
// the environment of an existing entry) are fixed on npmjs.com: the script takes
// you through each package that needs it and checks the result. Every package
// also gets "require 2FA and disallow bypass 2FA tokens" (`npm access set
// mfa=publish`); npm can't report that setting, so it's set on every run.
//
// Flags: --dry-run (plan only).
import {execFileSync, spawnSync} from 'node:child_process'
import {readFileSync} from 'node:fs'
import {dirname, join} from 'node:path'
import {createInterface} from 'node:readline/promises'
import {Writable} from 'node:stream'
import {fileURLToPath} from 'node:url'
import {styleText} from 'node:util'

const WORKFLOW = 'release.yml'
// GitHub repo that runs the release workflow. Hardcoded (not derived from the
// git remote, which may still point at the pre-rename slug) so trust binds to
// the correct repo.
const REPO = 'mikrojs/mikro'
// GitHub environment the publishing jobs run in.
const ENVIRONMENT = 'release'

// Run the npm pinned in scripts/package.json, resolve its CLI from npm's own manifest bin field.
const npmManifestPath = fileURLToPath(import.meta.resolve('npm/package.json'))
const npmManifest = JSON.parse(readFileSync(npmManifestPath, 'utf8')) as {bin: {npm: string}}
const NPM_CLI = join(dirname(npmManifestPath), npmManifest.bin.npm)

interface WorkspacePackage {
  name: string
  path: string
  private?: boolean
}

interface TrustEntry {
  id: string
  type: string
  file: string
  repository: string
  environment?: string
  permissions?: string[]
}

interface Plan {
  pkg: WorkspacePackage
  add: boolean
  revoke: TrustEntry[]
  // Settings to change on npmjs.com; empty when the entry is right.
  fix: string[]
}

const args = process.argv.slice(2)
const dryRun = args.includes('--dry-run')
// Populated from the interactive prompt when npm asks (EOTP); never a CLI arg.
let otp = ''

const listWorkspacePackages = (): WorkspacePackage[] =>
  JSON.parse(execFileSync('pnpm', ['m', 'ls', '--json', '--depth=-1'], {encoding: 'utf8'}))

const isPublic = (pkg: WorkspacePackage): boolean => !pkg.private
const byName = (a: WorkspacePackage, b: WorkspacePackage): number => a.name.localeCompare(b.name)
const isOurs = (e: TrustEntry): boolean =>
  e.type === 'github' && e.file === WORKFLOW && e.repository === REPO

// What the package's settings page still needs, given our entry (if any).
function settingsToFix(e: TrustEntry | undefined): string[] {
  if (!e) return ['manage dist-tags'] // a new entry gets the rest from the CLI
  const fix: string[] = []
  if (e.environment !== ENVIRONMENT) fix.push(`environment "${ENVIRONMENT}"`)
  if (!e.permissions?.includes('createPackage')) fix.push('publish directly')
  if (!e.permissions?.includes('manageDistTags')) fix.push('manage dist-tags')
  return fix
}

const settingsUrl = (pkg: WorkspacePackage): string =>
  `https://www.npmjs.com/package/${pkg.name}/access`

// npm reports the error code on stderr ("npm error code EXXX") and, for --json
// commands, in the body ({"error":{"code":"EXXX"}}). Match both via regex so we
// catch it wherever npm put it (and avoid JSON.parse / try-catch).
const errorCode = (stdout: string, stderr: string): string | null =>
  stderr.match(/^npm error code (E\w+)$/m)?.[1] ?? stdout.match(/"code":\s*"(E\w+)"/)?.[1] ?? null

// Human-readable error (npm's JSON summary, else the first non-code stderr
// line), so failure messages are actionable beyond the bare code.
const errorSummary = (stdout: string, stderr: string): string =>
  stdout.match(/"summary":\s*"([^"]+)"/)?.[1] ??
  stderr.match(/^npm error (?!code\b)(.+)$/m)?.[1] ??
  ''

async function prompt(question: string): Promise<string> {
  if (!process.stdin.isTTY) return ''
  const rl = createInterface({input: process.stdin, output: process.stdout})
  try {
    return (await rl.question(question)).trim()
  } finally {
    rl.close()
  }
}

// Like prompt(), but does not echo typed characters (for OTP entry): write the
// question, then read with a muted output so keystrokes stay hidden.
async function promptHidden(question: string): Promise<string> {
  if (!process.stdin.isTTY) return ''
  process.stdout.write(question)
  const muted = new Writable({write: (_chunk, _encoding, cb) => cb()})
  const rl = createInterface({input: process.stdin, output: muted, terminal: true})
  try {
    return (await rl.question('')).trim()
  } finally {
    rl.close()
    process.stdout.write('\n')
  }
}

function parseEntries(stdout: string): TrustEntry[] {
  const parsed = JSON.parse(stdout.trim() || '[]')
  if (Array.isArray(parsed)) return parsed as TrustEntry[]
  return parsed && parsed.id ? [parsed as TrustEntry] : []
}

// Run one npm command with the current OTP. On EOTP (missing/expired code)
// prompt for a fresh one and retry; any other failure is returned for the
// caller to surface and stop.
async function npm(
  pkg: WorkspacePackage,
  cmd: string[],
): Promise<{ok: boolean; code: string | null; stdout: string; stderr: string}> {
  for (;;) {
    // npm's trust parser only accepts the --otp=<code> form; `--otp <code>` is misread as a positional argument.
    const otpArgs = otp ? [`--otp=${otp}`] : []
    const result = spawnSync(process.execPath, [NPM_CLI, ...cmd, ...otpArgs], {
      cwd: pkg.path,
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'pipe'],
    })
    const stdout = result.stdout ?? ''
    const stderr = result.stderr ?? ''
    const code = result.status === 0 ? null : errorCode(stdout, stderr)
    if (code !== 'EOTP') return {ok: result.status === 0 && !code, code, stdout, stderr}
    const fresh = await promptHidden(
      'npm one-time password (from your authenticator, blank to abort): ',
    )
    if (!fresh) return {ok: false, code, stdout, stderr}
    otp = fresh
  }
}

const failDetail = (
  verb: string,
  res: {code: string | null; stdout: string; stderr: string},
): string => {
  const summary = errorSummary(res.stdout, res.stderr)
  return `${verb} failed (${res.code ?? '?'}${summary ? `: ${summary}` : ''})`
}

// Print npm's full output (stderr, else stdout) so failures are diagnosable.
const logNpmError = (res: {stdout: string; stderr: string}): void => {
  const text = res.stderr.trim() || res.stdout.trim()
  if (text) console.error(text)
}

const trust = (pkg: WorkspacePackage, cmd: string[]): ReturnType<typeof npm> =>
  npm(pkg, ['trust', ...cmd])

async function addTrust(pkg: WorkspacePackage): Promise<{ok: boolean; detail: string}> {
  const res = await trust(pkg, [
    'github',
    `--file=${WORKFLOW}`,
    `--repo=${REPO}`,
    `--env=${ENVIRONMENT}`,
    '--allow-publish',
    '--allow-stage-publish',
    '--yes',
  ])
  // E409 = already present (race with a concurrent setup); treat as success.
  if (res.ok || res.code === 'E409') return {ok: true, detail: `added ${REPO}`}
  logNpmError(res)
  return {ok: false, detail: failDetail('add', res)}
}

async function revokeTrust(
  pkg: WorkspacePackage,
  e: TrustEntry,
): Promise<{ok: boolean; detail: string}> {
  const res = await trust(pkg, ['revoke', pkg.name, `--id=${e.id}`])
  if (res.ok) return {ok: true, detail: `revoked ${e.repository}`}
  logNpmError(res)
  return {ok: false, detail: failDetail(`revoke ${e.repository}`, res)}
}

// Read a package's trust entries; exits on failure, since an auth error would
// repeat for every package.
async function readEntries(pkg: WorkspacePackage): Promise<TrustEntry[]> {
  const res = await trust(pkg, ['list', pkg.name, '--json'])
  if (!res.ok) {
    logNpmError(res)
    console.error(`\nCould not read trust config for ${pkg.name}: ${res.code ?? 'failed'}`)
    console.error('Ensure you are logged in (`npm login`) with a TOTP authenticator, then retry.')
    process.exit(1)
  }
  return parseEntries(res.stdout)
}

const packages = listWorkspacePackages().filter(isPublic).sort(byName)

// 1. Read current trust config (prompts for OTP) and 2. diff against desired.
console.log(
  `${styleText('bold', 'Desired trusted publisher:')} github · ${REPO} · ${WORKFLOW}` +
    ` · ${ENVIRONMENT} · publish + manage dist-tags`,
)
console.log(styleText('dim', `Reading current trust config for ${packages.length} package(s)...\n`))

const plans: Plan[] = []
for (const pkg of packages) {
  const entries = await readEntries(pkg)
  const ours = entries.find(isOurs)
  plans.push({
    pkg,
    add: !ours,
    revoke: entries.filter((e) => !isOurs(e)),
    fix: settingsToFix(ours),
  })
}

const changes = plans.filter((p) => p.add || p.revoke.length > 0 || p.fix.length > 0)
const MFA_NOTE = 'require 2FA and disallow bypass 2FA tokens'
const addCount = plans.filter((p) => p.add).length
const revokeCount = plans.reduce((n, p) => n + p.revoke.length, 0)
const fixCount = plans.filter((p) => p.fix.length > 0).length
const okCount = packages.length - changes.length

// 3. Summary.
if (changes.length === 0) {
  console.log(
    styleText('green', `Trusted publishing is correct for all ${packages.length} package(s).`),
  )
} else console.log(styleText('bold', 'Planned changes:'))
for (const p of changes) {
  console.log(`  ${styleText('bold', p.pkg.name)}`)
  for (const e of p.revoke)
    console.log(
      styleText(
        'red',
        `    - revoke ${e.repository} · ${e.file} · ${e.environment ?? '(any environment)'}`,
      ),
    )
  if (p.add) console.log(styleText('green', `    + add    ${REPO} · ${WORKFLOW} · ${ENVIRONMENT}`))
  if (p.fix.length > 0) console.log(styleText('yellow', `    ~ on npmjs.com: ${p.fix.join(', ')}`))
}
if (changes.length > 0)
  console.log(
    `\n${addCount} add, ${revokeCount} revoke, ${fixCount} to fix on npmjs.com, across` +
      ` ${changes.length} package(s); ${okCount} already correct.`,
  )
console.log(
  styleText('yellow', `~ every package: ${MFA_NOTE}`) +
    styleText('dim', " (npm can't report it, so it's set on every run)"),
)

if (dryRun) process.exit(0)

// 4. Confirm, then apply — stopping on the first hard failure.
const yes = ['y', 'yes'].includes((await prompt('\nProceed? [y/N] ')).toLowerCase())
if (!yes) {
  console.log('Aborted. No changes made.')
  process.exit(1)
}

console.log()
const counts = {added: 0, revoked: 0, fixed: 0}
for (const p of changes.filter((c) => c.add || c.revoke.length > 0)) {
  const parts: string[] = []
  let failed = false
  // npm allows only one trusted publisher per package, so revoke stale entries
  // before adding the desired one (otherwise the add is rejected with E400).
  for (const e of p.revoke) {
    const r = await revokeTrust(p.pkg, e)
    parts.push(r.detail)
    if (r.ok) counts.revoked += 1
    else failed = true
    if (failed) break
  }
  if (!failed && p.add) {
    const r = await addTrust(p.pkg)
    parts.push(r.detail)
    if (r.ok) counts.added += 1
    else failed = true
  }
  const mark = failed ? styleText('red', '✗') : styleText('green', '✓')
  console.log(`${mark} ${p.pkg.name.padEnd(26)} ${parts.join(', ')}`)
  if (failed) {
    console.error(
      '\nStopped on first failure — an auth / 2FA / permission error will repeat' +
        ' for the rest. Fix it and re-run; completed entries are idempotent.',
    )
    process.exit(1)
  }
}

// 5. Require 2FA for publishing, with no token bypass, on every package.
for (const pkg of packages) {
  const res = await npm(pkg, ['access', 'set', 'mfa=publish', pkg.name])
  const mark = res.ok ? styleText('green', '✓') : styleText('red', '✗')
  console.log(`${mark} ${pkg.name.padEnd(26)} ${res.ok ? MFA_NOTE : failDetail('set 2FA', res)}`)
  if (!res.ok) {
    logNpmError(res)
    process.exit(1)
  }
}

// 6. Take the user through each package whose settings need changing on
// npmjs.com, re-reading after each to confirm.
const toFix = changes.filter((p) => p.fix.length > 0)
const skipped: string[] = []
for (const [i, p] of toFix.entries()) {
  let fix = p.fix
  console.log(
    `\n${styleText('dim', `[${i + 1}/${toFix.length}]`)} ${styleText('bold', p.pkg.name)}`,
  )
  while (fix.length > 0) {
    console.log(`  Open ${styleText(['cyan', 'underline'], settingsUrl(p.pkg))}`)
    console.log(
      `  Under "Trusted publishing", edit the ${REPO} entry and set: ` +
        styleText('yellow', fix.join(', ')),
    )
    const answer = (await prompt('  Press Enter when saved (s to skip, q to quit): ')).toLowerCase()
    if (answer === 'q') process.exit(1)
    if (answer === 's') break
    fix = settingsToFix((await readEntries(p.pkg)).find(isOurs))
    if (fix.length > 0) console.log(styleText('red', `  Not yet: still missing ${fix.join(', ')}`))
  }
  if (fix.length === 0) {
    counts.fixed += 1
    console.log(styleText('green', `  ✓ ${p.pkg.name}`))
  } else skipped.push(p.pkg.name)
}

console.log(
  styleText(
    'green',
    `\nDone: ${counts.added} added, ${counts.revoked} revoked, ${counts.fixed} fixed on npmjs.com.`,
  ),
)
if (skipped.length > 0) {
  console.log(styleText('yellow', `Skipped: ${skipped.join(', ')}. Re-run to finish them.`))
  process.exit(1)
}
