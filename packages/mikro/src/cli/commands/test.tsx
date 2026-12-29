import * as pathlib from 'node:path'

import type {InferValue} from '@optique/core/parser'

import {agentEmit, agentResult, isAgentMode} from '../lib/agent.ts'
import {loadDeviceEnv} from '../lib/deploy.ts'
import {emitEnvEvent, formatDeployEvent} from '../lib/deployProgress.ts'
import {formatEnvDiff} from '../lib/envSync.ts'
import {parseMinifier, parseMinifyLevel} from '../lib/parseMinifier.ts'
import {parseSize} from '../lib/parseSize.ts'
import {getDevBuildDir, resolveProjectRoot} from '../lib/projectRoot.ts'
import {openSession} from '../lib/serial/openSession.ts'
import type {TestEvent} from '../lib/session.ts'
import {
  type BootSnapshotResult,
  discoverTestFiles,
  formatBootLine,
  formatBytes,
  formatHeapExceeded,
  formatHeapStale,
  formatMemorySummary,
  formatSuiteBreakdown,
  runTestManifest,
  runTestManifestIsolated,
  type TestFileResult,
  type TestRunOptions,
} from '../lib/testRunner.ts'
import type {args} from './test.args.ts'

// ── Colors ──────────────────────────────────────────────────────────

const green = (s: string) => `\x1b[32m${s}\x1b[0m`
const red = (s: string) => `\x1b[31m${s}\x1b[0m`
const yellow = (s: string) => `\x1b[33m${s}\x1b[0m`
const blue = (s: string) => `\x1b[34m${s}\x1b[0m`
const dim = (s: string) => `\x1b[2m${s}\x1b[0m`
const bold = (s: string) => `\x1b[1m${s}\x1b[0m`

// ── Run ─────────────────────────────────────────────────────────────

export async function run(config: InferValue<typeof args>): Promise<void> {
  const jsonOutput = config.json === true || isAgentMode(config.agent)
  // eslint-disable-next-line no-console
  const log = jsonOutput ? () => {} : (msg: string) => console.error(msg)

  const cwd = process.cwd()

  let heapTolerance: number | undefined
  if (config.heapTolerance !== undefined) {
    try {
      heapTolerance = parseSize(config.heapTolerance)
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err)
      if (jsonOutput) agentResult('test', {error: msg})
      else log(msg)
      process.exit(1)
    }
  }

  let testFiles: string[] = []
  try {
    testFiles = await discoverTestFiles(cwd, config.filters)
  } catch (err) {
    const msg = err instanceof Error ? err.message : String(err)
    if (jsonOutput) agentResult('test', {error: msg})
    else log(msg)
    process.exit(1)
  }

  if (testFiles.length === 0) {
    if (jsonOutput) {
      agentResult('test', {error: 'No test files found'})
    } else {
      log('No *.test.ts files found')
    }
    process.exit(1)
  }

  log(`Found ${testFiles.length} test file(s)`)

  // Confirm before overwriting device app
  if (!config.yes && !jsonOutput && process.stdin.isTTY) {
    const {createInterface} = await import('node:readline')
    const rl = createInterface({input: process.stdin, output: process.stderr})
    const answer = await new Promise<string>((resolve) => {
      rl.question('This will overwrite the app on the device. Continue? (y/N) ', resolve)
    })
    rl.close()
    if (answer.toLowerCase() !== 'y') {
      process.exit(0)
    }
  }

  // Connect to device
  const handles = await openSession({
    port: config.port,
    onConnecting: (path) => log(`Connecting to ${path}`),
  })
  const {session} = handles

  // Forward any non-TLV bytes from the device (boot banner, panic traces)
  // straight to stderr so a crash-looping or otherwise misbehaving device
  // is visible to the user instead of silently timing out the test run.
  // This also activates the shared messages$ pipeline; collectManifestEvents
  // piggybacks on the same hot observable.
  const sub = session.messages$.subscribe((event) => {
    if (event.type === 'raw' && !jsonOutput) {
      log(dim(event.text))
    } else if (event.type === 'raw' && jsonOutput) {
      agentEmit({type: 'log', level: 'raw', text: event.text})
    }
  })

  const {vars, policy, files, writeOptions} = await loadDeviceEnv({
    cwd: resolveProjectRoot(),
    mode: 'test',
    envFile: config.env,
  })
  // --isolate deploys once per file; say it once.
  let lastEnvNotice: string | undefined
  const timeoutMs = config.timeout ? parseInt(config.timeout, 10) : 60_000

  const options: TestRunOptions = {
    minify: !config.noMinify,
    bytecode: !config.noBytecode,
    minifier: parseMinifier(config.minifier),
    minifyLevel: parseMinifyLevel(config.minifyLevel),
    envVars: vars,
    envPolicy: policy,
    timeout: timeoutMs,
    buildDir: getDevBuildDir(),
    mikroEnv: 'test',
    updateHeapSnapshots: config.updateHeapSnapshots === true,
    ...(heapTolerance === undefined ? {} : {heapTolerance}),
  }

  const startTime = Date.now()
  let results: TestFileResult[]
  let boot: BootSnapshotResult | undefined

  try {
    const run = config.isolate === true ? runTestManifestIsolated : runTestManifest
    results = await run(session, testFiles, options, {
      onFileSkipped: (result) => {
        const relPath = pathlib.relative(cwd, result.file)
        if (jsonOutput) {
          agentEmit({type: 'file_skipped', file: relPath, missing: result.missing})
        } else {
          log(
            `${yellow('skip')} ${relPath} ${dim(`(the firmware lacks ${result.missing!.join(', ')})`)}`,
          )
        }
      },
      onFileStart: (file, i, total) => {
        const relPath = pathlib.relative(cwd, file)
        if (jsonOutput) {
          agentEmit({type: 'file_start', file: relPath, index: i, total})
        } else {
          log(`\n${bold(`[${i + 1}/${total}]`)} ${relPath}`)
        }
      },
      onFileDone: (result) => {
        const relPath = pathlib.relative(cwd, result.file)
        if (jsonOutput) {
          agentEmit({
            type: 'file_done',
            file: relPath,
            passed: result.passed,
            failed: result.failed,
            skipped: result.skipped,
            todo: result.todo,
            duration: result.duration,
            ...(typeof result.heapDelta === 'number' ? {heapDelta: result.heapDelta} : {}),
            ...(typeof result.sysUsed === 'number' ? {sysUsed: result.sysUsed} : {}),
            ...(typeof result.sysMinFree === 'number' ? {sysMinFree: result.sysMinFree} : {}),
            ...(typeof result.timerDelta === 'number' ? {timerDelta: result.timerDelta} : {}),
            ...(typeof result.pendingDelta === 'number' ? {pendingDelta: result.pendingDelta} : {}),
            ...(result.chip ? {chip: result.chip} : {}),
            ...(result.heapSnapshotAction ? {heapSnapshotAction: result.heapSnapshotAction} : {}),
            ...(typeof result.heapSnapshotStored === 'number'
              ? {heapSnapshotStored: result.heapSnapshotStored}
              : {}),
            ...(typeof result.heapSnapshotPrevious === 'number'
              ? {heapSnapshotPrevious: result.heapSnapshotPrevious}
              : {}),
            ...(result.error ? {error: result.error} : {}),
          })
        } else {
          renderFileSummary(result, relPath)
          renderLeakReport(result)
        }
      },
      onEvent: (event, file) => {
        if (jsonOutput) {
          emitAgentTestEvent(event, pathlib.relative(cwd, file), config.diagnostics === true)
          return
        }
        renderTestEvent(event, config.diagnostics === true)
      },
      onBoot: (result) => {
        boot = result
        if (jsonOutput) {
          agentEmit({
            type: 'boot',
            chip: result.chip,
            action: result.action,
            ...result.measured,
            ...(result.stored ? {stored: result.stored} : {}),
          })
          return
        }
        log(`  ${formatBootLine(result, '-u')}`)
      },
      onDeployEvent: (event) => {
        if (event.type === 'env_diff') {
          const notice = formatEnvDiff(event.diff, files, `mikro test ${writeOptions}`)
          if (notice === undefined || notice.text === lastEnvNotice) return
          lastEnvNotice = notice.text
          if (jsonOutput) emitEnvEvent(event)
          else log(notice.text)
          return
        }
        if (jsonOutput) {
          if (event.type === 'uploading' || event.type === 'checking') {
            agentEmit({
              type: `deploy_${event.type}`,
              file: event.file,
              index: event.index,
              total: event.total,
            })
          }
          emitEnvEvent(event)
          return
        }
        const msg = formatDeployEvent(event)
        if (msg !== null) log(dim(`  ${msg}`))
      },
      onLog: (level, text, file) => {
        const relPath = pathlib.relative(cwd, file)
        if (jsonOutput) {
          agentEmit({type: 'log', file: relPath, level, text})
          return
        }
        // Supervisor announcements and other 'debug'-level events are
        // internal plumbing noise by default; only surface them when the
        // user asked for diagnostics.
        if (level === 'debug' && config.diagnostics !== true) return
        const color = level === 'error' ? red : level === 'warn' ? yellow : dim
        log(`      ${color(text)}`)
      },
      log: jsonOutput ? undefined : (msg) => log(dim(msg)),
    })
  } finally {
    sub.unsubscribe()
    handles.close()
  }

  // Aggregate
  const totals = results.reduce(
    (acc, r) => ({
      passed: acc.passed + r.passed,
      failed: acc.failed + r.failed,
      skipped: acc.skipped + r.skipped,
      todo: acc.todo + r.todo,
    }),
    {passed: 0, failed: 0, skipped: 0, todo: 0},
  )
  // Files that ended with an error (timeout, crash, no results) instead
  // of a run_done. They carry no per-test counts, so they must fail the
  // run on their own — otherwise a file that dies at load (or a run that
  // aborts mid-way) reports PASS over tests that never executed.
  const erroredFiles = results.filter((r) => r.error)
  const skippedFiles = results.filter((r) => r.missing !== undefined)

  if (jsonOutput) {
    agentResult('test', {
      ...totals,
      total: totals.passed + totals.failed + totals.skipped + totals.todo,
      erroredFiles: erroredFiles.length,
      skippedFiles: skippedFiles.length,
      ...(boot ? {boot} : {}),
      files: results.map((r) => ({
        file: pathlib.relative(cwd, r.file),
        passed: r.passed,
        failed: r.failed,
        skipped: r.skipped,
        todo: r.todo,
        duration: r.duration,
        error: r.error,
        missing: r.missing,
        heapDelta: r.heapDelta,
        sysUsed: r.sysUsed,
        sysMinFree: r.sysMinFree,
        timerDelta: r.timerDelta,
        pendingDelta: r.pendingDelta,
        chip: r.chip,
        heapSnapshotAction: r.heapSnapshotAction,
        heapSnapshotStored: r.heapSnapshotStored,
        heapSnapshotPrevious: r.heapSnapshotPrevious,
      })),
    })
  } else {
    renderAlertSummary(results, cwd, boot)
    renderAggregate(
      totals,
      erroredFiles.length,
      skippedFiles.length,
      results.length,
      Date.now() - startTime,
    )
  }

  process.exit(totals.failed > 0 || erroredFiles.length > 0 ? 1 : 0)
}

// ── Rendering ───────────────────────────────────────────────────────

/** Agent-mode (NDJSON) counterpart of renderTestEvent: per-test results
 *  with names and failure messages, so a failing run is debuggable from
 *  the stream without re-running under the human reporter. run_done
 *  (e:6) is omitted — file_done already carries the file summary — and
 *  heap samples (e:8) only emit under --diagnostics, mirroring the
 *  human reporter's noise threshold. */
function emitAgentTestEvent(event: TestEvent, file: string, diagnostics: boolean): void {
  const d = event.data
  const base = {type: 'test_event', file}
  switch (d.e) {
    case 1: // suite_start
      agentEmit({...base, event: 'suite', suite: d.s})
      break
    case 2: // test_pass
      agentEmit({...base, event: 'pass', name: d.t, duration: d.d})
      break
    case 3: // test_fail
      agentEmit({...base, event: 'fail', name: d.t, duration: d.d, message: d.m})
      break
    case 4: // test_skip
      agentEmit({...base, event: 'skip', name: d.t})
      break
    case 9: // test_todo
      agentEmit({...base, event: 'todo', name: d.t})
      break
    case 8: // heap sample
      if (!diagnostics) break
      agentEmit({
        ...base,
        event: 'heap',
        heapUsed: d.u,
        heapTotal: d.t,
        ...(typeof d.f === 'number' ? {systemFree: d.f} : {}),
        ...(typeof d.mf === 'number' ? {systemMinFree: d.mf} : {}),
      })
      break
  }
}

function renderTestEvent(event: TestEvent, diagnostics: boolean): void {
  const d = event.data
  switch (d.e) {
    case 1: // suite_start
      // eslint-disable-next-line no-console
      console.error(`  ${d.s}`)
      break
    case 2: // test_pass
      // eslint-disable-next-line no-console
      console.error(`    ${green('✓')} ${dim(String(d.t))} ${dim(`(${d.d}ms)`)}`)
      break
    case 3: // test_fail
      // eslint-disable-next-line no-console
      console.error(`    ${red('✗')} ${String(d.t)} ${dim(`(${d.d}ms)`)}`)
      // eslint-disable-next-line no-console
      console.error(`      ${red(String(d.m))}`)
      break
    case 4: // test_skip
      // eslint-disable-next-line no-console
      console.error(`    ${yellow('-')} ${dim(String(d.t))}`)
      break
    case 9: // test_todo
      // eslint-disable-next-line no-console
      console.error(`    ${blue('□')} ${dim(String(d.t))}`)
      break
    case 7: // beforeAll threw; the suite's tests fail with a pointer here
      // eslint-disable-next-line no-console
      console.error(`    ${red(`✗ beforeAll failed: ${String(d.m)}`)}`)
      break
    case 8: {
      if (!diagnostics) break
      const used = ((d.u as number) / 1024) | 0
      const total = ((d.t as number) / 1024) | 0
      const free = total - used
      const parts = [`heap: ${used}/${total}KB, free: ${free}KB`]
      if (typeof d.f === 'number') {
        parts.push(`sysFree: ${(d.f / 1024) | 0}KB`)
      }
      if (typeof d.mf === 'number') {
        parts.push(`sysMinFree: ${(d.mf / 1024) | 0}KB`)
      }
      // eslint-disable-next-line no-console
      console.error(dim(`  [${parts.join(', ')}]`))
      break
    }
  }
}

/**
 * "updated heap snapshot for esp32c3: 12.1KB → 11.8KB (-300B)"
 *
 * Retained heap, so down is the win: green for a drop, red for growth. Segments
 * are dimmed individually rather than wrapping the whole line, because the
 * colour reset that ends the delta would otherwise clear the dim as well.
 */
function formatSnapshotUpdate(chip: string, result: TestFileResult): string {
  const before = result.heapSnapshotPrevious ?? 0
  const after = result.heapSnapshotStored ?? 0
  const change = after - before
  const delta = change > 0 ? red(`+${formatBytes(change)}`) : green(formatBytes(change))
  const head = `updated heap snapshot for ${chip}: ${formatBytes(before)} → ${formatBytes(after)} (`
  return `${dim(head)}${delta}${dim(')')}`
}

function renderLeakReport(result: TestFileResult): void {
  const chip = result.chip ?? 'unknown'
  switch (result.heapSnapshotAction) {
    case 'created':
      // eslint-disable-next-line no-console
      console.error(
        `  ${dim(`wrote heap snapshot for ${chip}: ${formatBytes(result.heapSnapshotStored ?? 0)}`)}`,
      )
      break
    case 'updated': {
      // eslint-disable-next-line no-console
      console.error(`  ${formatSnapshotUpdate(chip, result)}`)
      break
    }
    case 'exceeded': {
      // eslint-disable-next-line no-console
      console.error(`  ${formatHeapExceeded(result, chip)}`)
      for (const line of formatSuiteBreakdown(result)) {
        // eslint-disable-next-line no-console
        console.error(line)
      }
      break
    }
    case 'stale': {
      // eslint-disable-next-line no-console
      console.error(
        `  ${dim(`heap snapshot stale for ${chip}: ${formatHeapStale(result)}. Re-run with -u to record it.`)}`,
      )
      break
    }
    case 'skipped':
      // eslint-disable-next-line no-console
      console.error(
        `  ${dim(`heap snapshot untouched for ${chip}: ${result.failed > 0 ? 'tests failed' : 'no tests ran'}`)}`,
      )
      break
    case 'ok':
    default:
      break
  }
  if ((result.timerDelta ?? 0) > 0) {
    const n = result.timerDelta!
    // eslint-disable-next-line no-console
    console.error(`  ${yellow(`⚠ ${n} leaked timer${n === 1 ? '' : 's'}`)}`)
  }
  if ((result.pendingDelta ?? 0) > 0) {
    const n = result.pendingDelta!
    // eslint-disable-next-line no-console
    console.error(`  ${yellow(`⚠ ${n} in-flight HTTP request${n === 1 ? '' : 's'} at teardown`)}`)
  }
}

function renderFileSummary(result: TestFileResult, _relPath: string): void {
  if (result.error) {
    // eslint-disable-next-line no-console
    console.error(`  ${red('ERROR')}: ${result.error}`)
    return
  }
  const parts: string[] = []
  if (result.passed > 0) parts.push(green(`${result.passed} passed`))
  if (result.failed > 0) parts.push(red(`${result.failed} failed`))
  if (result.skipped > 0) parts.push(yellow(`${result.skipped} skipped`))
  if (result.todo > 0) parts.push(blue(`${result.todo} todo`))
  const meta = [`${result.duration}ms`, ...formatMemorySummary(result)]
  // eslint-disable-next-line no-console
  console.error(`  ${parts.join(', ')} ${dim(`(${meta.join(', ')})`)}`)
}

function formatDuration(ms: number): string {
  if (ms < 1000) return `${ms}ms`
  return `${(ms / 1000).toFixed(1)}s`
}

function renderAlertSummary(
  results: TestFileResult[],
  cwd: string,
  boot: BootSnapshotResult | undefined,
): void {
  const errored = results.filter((r) => r.error)
  const exceeded = results.filter((r) => r.heapSnapshotAction === 'exceeded')
  const stale = results.filter((r) => r.heapSnapshotAction === 'stale')
  const timerLeaks = results.filter((r) => (r.timerDelta ?? 0) > 0)
  const httpLeaks = results.filter((r) => (r.pendingDelta ?? 0) > 0)
  // The boot line prints before the first file, hundreds of lines up by the
  // time a suite finishes, so repeat a regression here.
  const bootExceeded = boot?.action === 'exceeded' ? boot : undefined
  if (
    errored.length === 0 &&
    exceeded.length === 0 &&
    stale.length === 0 &&
    timerLeaks.length === 0 &&
    httpLeaks.length === 0 &&
    bootExceeded === undefined
  ) {
    return
  }
  const rel = (f: string) => pathlib.relative(cwd, f)
  // eslint-disable-next-line no-console
  console.error(`\n${bold('Alerts:')}`)
  for (const r of errored) {
    // eslint-disable-next-line no-console
    console.error(`  ${red(`✗ ${rel(r.file)}: ${r.error}`)}`)
  }
  if (exceeded.length > 0) {
    const items = exceeded
      .map(
        (r) => `${rel(r.file)} (+${formatBytes((r.heapDelta ?? 0) - (r.heapSnapshotStored ?? 0))})`,
      )
      .join(', ')
    // eslint-disable-next-line no-console
    console.error(`  ${yellow(`⚠ heap exceeded: ${items}`)}`)
    // eslint-disable-next-line no-console
    console.error(`    ${dim('Re-run with -u to accept.')}`)
  }
  if (stale.length > 0) {
    const items = stale.map((r) => `${rel(r.file)} (${formatHeapStale(r)})`).join(', ')
    // eslint-disable-next-line no-console
    console.error(`  ${dim(`heap stale: ${items}`)}`)
  }
  if (bootExceeded) {
    // The line carries its own label, ⚠ and instruction.
    // eslint-disable-next-line no-console
    console.error(`  ${formatBootLine(bootExceeded, '-u')}`)
  }
  if (timerLeaks.length > 0) {
    const items = timerLeaks.map((r) => `${rel(r.file)} (${r.timerDelta})`).join(', ')
    // eslint-disable-next-line no-console
    console.error(`  ${yellow(`⚠ leaked timers: ${items}`)}`)
  }
  if (httpLeaks.length > 0) {
    const items = httpLeaks.map((r) => `${rel(r.file)} (${r.pendingDelta})`).join(', ')
    // eslint-disable-next-line no-console
    console.error(`  ${yellow(`⚠ in-flight HTTP: ${items}`)}`)
  }
}

function renderAggregate(
  totals: {passed: number; failed: number; skipped: number; todo: number},
  erroredFileCount: number,
  skippedFileCount: number,
  fileCount: number,
  totalMs: number,
): void {
  const total = totals.passed + totals.failed + totals.skipped + totals.todo
  const ok = totals.failed === 0 && erroredFileCount === 0
  const status = ok ? green(bold('PASS')) : red(bold('FAIL'))
  const parts: string[] = []
  if (totals.passed > 0) parts.push(green(`${totals.passed} passed`))
  if (totals.failed > 0) parts.push(red(`${totals.failed} failed`))
  if (erroredFileCount > 0) {
    parts.push(red(`${erroredFileCount} file${erroredFileCount === 1 ? '' : 's'} errored`))
  }
  if (totals.skipped > 0) parts.push(yellow(`${totals.skipped} skipped`))
  if (totals.todo > 0) parts.push(blue(`${totals.todo} todo`))
  if (skippedFileCount > 0) {
    parts.push(yellow(`${skippedFileCount} file${skippedFileCount === 1 ? '' : 's'} skipped`))
  }

  // eslint-disable-next-line no-console
  console.error(
    `\n${status} ${parts.join(', ')} (${total} tests across ${fileCount} files) ${dim(formatDuration(totalMs))}`,
  )
}

// No interactive Ink component yet (non-interactive only for now)
export default function _Test() {
  return null
}
