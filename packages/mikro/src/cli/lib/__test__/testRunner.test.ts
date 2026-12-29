/**
 * Contract tests for collectManifestEvents, the reducer that turns the
 * firmware supervisor's event stream into one TestFileResult per test file.
 *
 * The device supervisor emits:
 *   - `[supervisor] running N/M: /test/path.js` (MSG_DEBUG) before each file
 *   - test events (MSG_TEST) during the file
 *   - `e:6` run_done at the end of each file
 *   - MSG_MANIFEST_DONE after the last file
 *
 * The CLI reducer treats the supervisor announcement as the single source
 * of truth for file identity. This matters because:
 *   - Each test file's per-file serve loop calls MIK_ProtocolOpen, which
 *     means a CMD_HELLO during a manifest run can yield extra MSG_READY
 *     frames that aren't crash signals.
 *   - The device may crash-reboot mid-manifest and re-run files; the CLI
 *     needs to detect the backward jump and bail cleanly.
 *   - Ordinal counting breaks as soon as any e:6 is missed or any file
 *     runs out of order.
 */
import {mkdirSync, mkdtempSync, realpathSync, rmSync, writeFileSync} from 'node:fs'
import {tmpdir} from 'node:os'
import * as pathlib from 'node:path'

import {defer, firstValueFrom, of, Subject} from 'rxjs'
import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import {readBootSnapshot, readSnapshot, writeSnapshot} from '../heapSnapshots.ts'
import type {ReadyEvent, ReplEvent, ReplSession, TestEvent} from '../session.ts'
import {
  applyHeapSnapshot,
  collectManifestEvents,
  formatBootLine,
  formatBytes,
  formatHeapExceeded,
  formatHeapStale,
  formatSuiteBreakdown,
  runTestManifest,
  runTestManifestIsolated,
  type TestFileResult,
  type TestManifestCallbacks,
} from '../testRunner.ts'

// ── Mock session ────────────────────────────────────────────────────

function mockSession(): {session: ReplSession; emit: (event: ReplEvent) => void} {
  const messages$ = new Subject<ReplEvent>()
  const session = {
    messages$: messages$.asObservable(),
    ready$: new Subject<ReadyEvent>().asObservable(),
    awaitReady$: () => new Subject<ReadyEvent>().asObservable(),
    eval() {},
    directive() {},
    complete() {},
    exit() {},
    deploy() {
      throw new Error('not used')
    },
    eraseApp: async () => {},
    eraseAll: async () => {},
    config: {list: async () => [], set: async () => {}, delete: async () => {}},
    restart() {},
    close() {},
  } as unknown as ReplSession
  return {session, emit: (event) => messages$.next(event)}
}

// ── Event builders ──────────────────────────────────────────────────

const announce = (idx: number, total: number, path: string): ReplEvent => ({
  type: 'debug',
  text: `[supervisor] running ${idx}/${total}: ${path}`,
})

const testEvent = (data: Record<string, unknown>): TestEvent => ({type: 'test', data})

const runDone = (p = 1, f = 0, k = 0, o = 0, d = 10): TestEvent => testEvent({e: 6, p, f, k, o, d})

const testPass = (suite: string, name: string): TestEvent =>
  testEvent({e: 2, s: suite, t: name, d: 1})

const manifestDone = (): ReplEvent => ({type: 'manifest_done'})

// ── Callback recorder ───────────────────────────────────────────────

interface Recorded {
  starts: {file: string; index: number}[]
  dones: {file: string; index: number; passed: number; failed: number; error?: string}[]
  events: {file: string; eCode: number}[]
}

function recorder(): {cb: TestManifestCallbacks; rec: Recorded} {
  const rec: Recorded = {starts: [], dones: [], events: []}
  const cb: TestManifestCallbacks = {
    onFileStart: (file, index) => rec.starts.push({file, index}),
    onFileDone: (result, index) =>
      rec.dones.push({
        file: result.file,
        index,
        passed: result.passed,
        failed: result.failed,
        error: result.error,
      }),
    onEvent: (event, file) => rec.events.push({file, eCode: (event.data as {e: number}).e}),
  }
  return {cb, rec}
}

// ── Tests ────────────────────────────────────────────────────────────

describe('collectManifestEvents', () => {
  const TIMEOUT = 60_000

  // Test files are named by their path relative to the project (the cwd).
  let cwd: {mockRestore(): void}
  beforeEach(() => {
    cwd = vi.spyOn(process, 'cwd').mockReturnValue('/cwd')
  })
  afterEach(() => cwd.mockRestore())

  const testFiles = ['/cwd/test/a.test.ts', '/cwd/test/b.test.ts', '/cwd/test/c.test.ts']
  const devicePaths = ['/test/a.test.js', '/test/b.test.js', '/test/c.test.js']

  it('normal flow: announcement drives index, e:6 closes file, manifest_done ends run', async () => {
    const {session, emit} = mockSession()
    const {cb, rec} = recorder()

    const promise = collectManifestEvents(session, testFiles, TIMEOUT, cb)
    // Yield once so the subscription is active before we emit.
    await Promise.resolve()

    for (let i = 0; i < testFiles.length; i++) {
      emit(announce(i + 1, testFiles.length, devicePaths[i]!))
      emit(testPass('suite', 'test1'))
      emit(runDone(1, 0, 0, 0, 42))
    }
    emit(manifestDone())

    const results = await promise

    expect(rec.starts.map((s) => s.index)).toEqual([0, 1, 2])
    expect(rec.dones.map((d) => d.index)).toEqual([0, 1, 2])
    expect(results.map((r) => r.passed)).toEqual([1, 1, 1])
    expect(results.map((r) => r.error)).toEqual([undefined, undefined, undefined])
  })

  it('MSG_READY spam does not false-trigger crash detection', async () => {
    // Defensive: any MSG_READY arriving mid-manifest (e.g. from a stray
    // CMD_HELLO or a future protocol change) must be ignored entirely.
    // Only supervisor announcements can signal state changes.
    const {session, emit} = mockSession()
    const {cb, rec} = recorder()

    const promise = collectManifestEvents(session, testFiles, TIMEOUT, cb)
    await Promise.resolve()

    const ready: ReadyEvent = {type: 'ready', chip: 'esp32c6', id: null, version: null}

    emit(announce(1, 3, devicePaths[0]!))
    for (let i = 0; i < 10; i++) emit(ready)
    emit(testPass('suite', 'test1'))
    for (let i = 0; i < 10; i++) emit(ready)
    emit(runDone())
    emit(announce(2, 3, devicePaths[1]!))
    for (let i = 0; i < 10; i++) emit(ready)
    emit(testPass('suite', 'test1'))
    emit(runDone())
    emit(announce(3, 3, devicePaths[2]!))
    emit(testPass('suite', 'test1'))
    emit(runDone())
    emit(manifestDone())

    const results = await promise
    expect(results.every((r) => r.error === undefined)).toBe(true)
    expect(rec.dones.length).toBe(3)
  })

  it('backward jump in supervisor announcement signals device crash', async () => {
    // When the device panics mid-manifest it reboots and the supervisor
    // restarts from file 1. Without detection, later events would overwrite
    // already-closed earlier results. Detection: an announcement for an
    // earlier index than the current one after we've seen test events.
    const {session, emit} = mockSession()
    const {cb, rec} = recorder()

    const promise = collectManifestEvents(session, testFiles, TIMEOUT, cb)
    await Promise.resolve()

    emit(announce(1, 3, devicePaths[0]!))
    emit(testPass('suite', 'ok'))
    emit(runDone())
    emit(announce(2, 3, devicePaths[1]!))
    emit(testPass('suite', 'in-flight'))
    // Device crashes and reboots — supervisor announces file 1 again.
    emit(announce(1, 3, devicePaths[0]!))

    const results = await promise

    // File 0 completed cleanly with the first run_done.
    expect(results[0]!.passed).toBe(1)
    expect(results[0]!.error).toBeUndefined()
    // File 1 was in flight when the crash happened — annotated with error.
    expect(results[1]!.error).toMatch(/restarted unexpectedly/i)
    // File 2 never started — the finalization pass marks it errored so
    // the summary can't report PASS over a file that never ran.
    expect(results[2]!.passed).toBe(0)
    expect(results[2]!.error).toMatch(/no results/i)
    // Only two onFileStart calls (files 0 and 1). No start for the re-run.
    expect(rec.starts.map((s) => s.index)).toEqual([0, 1])
  })

  it('forward jump fires onFileStart for the target and closes skipped files as errored', async () => {
    // If an e:6 is missed (dropped frame, crash before emit, or a file
    // that died at load without reporting), the next supervisor
    // announcement may skip over an index. The reducer must fire
    // onFileStart for the announced target AND close out the skipped
    // index as errored — a file that produced no results must never
    // count as a silent zero in the totals (the fs.test load-crash bug).
    const {session, emit} = mockSession()
    const {cb, rec} = recorder()

    const promise = collectManifestEvents(session, testFiles, TIMEOUT, cb)
    await Promise.resolve()

    emit(announce(1, 3, devicePaths[0]!))
    emit(testPass('suite', 'ok'))
    emit(runDone())
    // Skip file 1 — jump straight to file 2.
    emit(announce(3, 3, devicePaths[2]!))
    emit(testPass('suite', 'ok'))
    emit(runDone())
    emit(manifestDone())

    const results = await promise

    expect(rec.starts.map((s) => s.index)).toEqual([0, 2])
    expect(rec.dones.map((d) => d.index)).toEqual([0, 1, 2])
    expect(rec.dones.find((d) => d.index === 1)?.error).toMatch(/no results/i)
    expect(results[1]!.error).toMatch(/no results/i)
    expect(results[0]!.error).toBeUndefined()
    expect(results[2]!.error).toBeUndefined()
  })

  it('per-file timeout resets on run_done so each file gets its full budget', async () => {
    // The -t/--timeout flag is documented as "per-file". The reducer
    // implements this by re-arming an internal timer on each advance so
    // a fast file doesn't eat budget that a slow subsequent file needs.
    vi.useFakeTimers()
    try {
      const {session, emit} = mockSession()
      const {cb} = recorder()
      const PER_FILE_TIMEOUT = 1000

      const promise = collectManifestEvents(session, testFiles, PER_FILE_TIMEOUT, cb)
      await Promise.resolve()

      emit(announce(1, 3, devicePaths[0]!))
      emit(testPass('suite', 'quick'))
      // Advance 800ms — less than the per-file budget.
      vi.advanceTimersByTime(800)
      emit(runDone())
      // Advance to next file. The timer must have reset; if it fired at
      // 1000ms wall-clock from subscription, we would already have timed
      // out before any events for file 1 could be received.
      emit(announce(2, 3, devicePaths[1]!))
      // Advance another 800ms — total 1600ms from subscription, but only
      // 800ms since the last run_done.
      vi.advanceTimersByTime(800)
      emit(testPass('suite', 'slow but in budget'))
      emit(runDone())
      emit(announce(3, 3, devicePaths[2]!))
      emit(testPass('suite', 'ok'))
      emit(runDone())
      emit(manifestDone())

      const results = await promise
      expect(results.every((r) => r.error === undefined)).toBe(true)
    } finally {
      vi.useRealTimers()
    }
  })

  it('two silent windows produce a timeout on the in-flight file and account the rest', async () => {
    // One silent window is only a warning (a slow TLS handshake can stall
    // 60s+ without emitting while the file is healthy — seen on esp32c6).
    // A second consecutive silent window means the device is gone: the
    // in-flight file fails with Timeout and every remaining file is
    // closed as errored so the summary cannot report PASS over them.
    vi.useFakeTimers()
    try {
      const {session, emit} = mockSession()
      const {cb} = recorder()
      const PER_FILE_TIMEOUT = 1000

      const promise = collectManifestEvents(session, testFiles, PER_FILE_TIMEOUT, cb)
      await Promise.resolve()

      emit(announce(1, 3, devicePaths[0]!))
      emit(testPass('suite', 'ok'))
      emit(runDone())
      emit(announce(2, 3, devicePaths[1]!))
      emit(testPass('suite', 'started'))
      // Device goes silent through the grace window and beyond.
      await vi.advanceTimersByTimeAsync(2500)

      const results = await promise
      expect(results[0]!.error).toBeUndefined()
      expect(results[1]!.error).toMatch(/Timeout/i)
      expect(results[2]!.error).toMatch(/no results/i)
    } finally {
      vi.useRealTimers()
    }
  })

  it('a single silent window warns but the run continues when events resume', async () => {
    vi.useFakeTimers()
    try {
      const {session, emit} = mockSession()
      const logs: string[] = []
      const {cb} = recorder()
      cb.onLog = (level, text) => logs.push(`${level}:${text}`)
      const PER_FILE_TIMEOUT = 1000

      const promise = collectManifestEvents(session, testFiles, PER_FILE_TIMEOUT, cb)
      await Promise.resolve()

      emit(announce(1, 3, devicePaths[0]!))
      emit(testPass('suite', 'slow start'))
      // Silent past one window — grace warning, not a failure.
      await vi.advanceTimersByTimeAsync(1500)
      // Device comes back and finishes everything.
      emit(testPass('suite', 'recovered'))
      emit(runDone(2))
      emit(announce(2, 3, devicePaths[1]!))
      emit(testPass('suite', 'ok'))
      emit(runDone())
      emit(announce(3, 3, devicePaths[2]!))
      emit(testPass('suite', 'ok'))
      emit(runDone())
      emit(manifestDone())

      const results = await promise
      expect(results.every((r) => r.error === undefined)).toBe(true)
      expect(logs.some((l) => /no events for/i.test(l))).toBe(true)
    } finally {
      vi.useRealTimers()
    }
  })

  it('two test files sharing a basename are not silently collapsed', async () => {
    // When the user organizes tests by feature (unit/foo.test.ts and
    // integration/foo.test.ts), the basename-only fallback must not
    // attribute events from both files to whichever one is matched first.
    const {session, emit} = mockSession()
    const {cb, rec} = recorder()

    const ambigFiles = ['/cwd/unit/foo.test.ts', '/cwd/integration/foo.test.ts']
    const ambigDevice = ['/unit/foo.test.js', '/integration/foo.test.js']

    const promise = collectManifestEvents(session, ambigFiles, TIMEOUT, cb)
    await Promise.resolve()

    emit(announce(1, 2, ambigDevice[0]!))
    emit(testPass('suite', 'first'))
    emit(runDone(1))
    emit(announce(2, 2, ambigDevice[1]!))
    emit(testPass('suite', 'second'))
    emit(runDone(1))
    emit(manifestDone())

    await promise

    expect(rec.starts.map((s) => s.index)).toEqual([0, 1])
    expect(rec.dones.map((d) => d.index)).toEqual([0, 1])
  })

  it('eval_error attaches a fatal error to the in-flight file', async () => {
    const {session, emit} = mockSession()
    const {cb} = recorder()

    const promise = collectManifestEvents(session, testFiles, TIMEOUT, cb)
    await Promise.resolve()

    emit(announce(1, 3, devicePaths[0]!))
    emit({type: 'eval_error', text: 'SyntaxError: unexpected token'})
    // Supervisor continues.
    emit(runDone(0, 1))
    emit(announce(2, 3, devicePaths[1]!))
    emit(testPass('suite', 'ok'))
    emit(runDone())
    emit(announce(3, 3, devicePaths[2]!))
    emit(testPass('suite', 'ok'))
    emit(runDone())
    emit(manifestDone())

    const results = await promise
    expect(results[0]!.error).toMatch(/Fatal error/i)
    expect(results[1]!.error).toBeUndefined()
    expect(results[2]!.error).toBeUndefined()
  })
})

describe('collectManifestEvents heap figures', () => {
  const TIMEOUT = 60_000
  const testFiles = ['/cwd/test/a.test.ts']
  // Test files are named by their path relative to the project (the cwd).
  let cwd: {mockRestore(): void}
  beforeEach(() => {
    cwd = vi.spyOn(process, 'cwd').mockReturnValue('/cwd')
  })
  afterEach(() => cwd.mockRestore())

  async function reduce(events: TestEvent[]): Promise<TestFileResult> {
    const {session, emit} = mockSession()
    const {cb} = recorder()
    const promise = collectManifestEvents(session, testFiles, TIMEOUT, cb)
    await Promise.resolve()
    emit(announce(1, 1, '/test/a.test.js'))
    for (const event of events) emit(event)
    emit(manifestDone())
    return (await promise)[0]!
  }

  it('hr is the retained figure, even when the endpoints disagree', async () => {
    // A file with two beforeAlls: the endpoints span only the last suite,
    // while hr sums every suite against its own baseline.
    const result = await reduce([
      testEvent({e: 6, p: 6, f: 0, k: 0, o: 0, d: 1, hb: 50_000, ha: 50_152, hr: 3520}),
    ])
    expect(result.heapDelta).toBe(3520)
  })

  it('falls back to the endpoints for firmware predating hr', async () => {
    const result = await reduce([
      testEvent({e: 6, p: 1, f: 0, k: 0, o: 0, d: 1, hb: 50_000, ha: 50_152}),
    ])
    expect(result.heapDelta).toBe(152)
  })

  it('suite_end with hr feeds the per-suite breakdown, in run order', async () => {
    const result = await reduce([
      testEvent({e: 5, s: 'lifecycle', hr: 120}),
      testEvent({e: 5, s: 'over wifi', hr: 3400, su: 71_680}),
      testEvent({e: 6, p: 6, f: 0, k: 0, o: 0, d: 1, hr: 3520, su: 71_680}),
    ])
    expect(result.suites).toEqual([
      {name: 'lifecycle', retained: 120},
      {name: 'over wifi', retained: 3400, sysUsed: 71_680},
    ])
    expect(result.sysUsed).toBe(71_680)
  })

  it('a suite_end without hr (skipped suite, old firmware) records no suite', async () => {
    const result = await reduce([
      testEvent({e: 5, s: 'gated off'}),
      testEvent({e: 6, p: 1, f: 0, k: 0, o: 0, d: 1, hr: 10}),
    ])
    expect(result.suites).toBeUndefined()
  })
})

describe('applyHeapSnapshot', () => {
  let root: string
  const chip = 'esp32c6'

  beforeEach(() => {
    root = mkdtempSync(pathlib.join(tmpdir(), 'heap-gate-'))
  })
  afterEach(() => {
    rmSync(root, {recursive: true, force: true})
  })

  /** Create the test file so the snapshot's prune-on-write keeps its entry. */
  function fileResult(figures: Partial<TestFileResult>): TestFileResult {
    const file = pathlib.join(root, 'test/a.test.ts')
    mkdirSync(pathlib.dirname(file), {recursive: true})
    writeFileSync(file, '')
    return {file, events: [], passed: 1, failed: 0, skipped: 0, todo: 0, duration: 1, ...figures}
  }

  it('a retained regression trips the gate and names itself', () => {
    const result = fileResult({heapDelta: 4000, sysUsed: 70_000})
    writeSnapshot(root, result.file, chip, {heapDelta: 3000, sysUsed: 70_000})
    applyHeapSnapshot(result, root, chip, {})
    expect(result.heapSnapshotAction).toBe('exceeded')
    expect(result.heapSnapshotExceeded).toEqual(['retained'])
  })

  it('a peak regression trips the gate on its own, with retention inside its band', () => {
    // 3010 is 10 bytes over 3000, inside the 256-byte floor; the peak is
    // 8KB over, past its 5% band.
    const result = fileResult({heapDelta: 3010, sysUsed: 78_000})
    writeSnapshot(root, result.file, chip, {heapDelta: 3000, sysUsed: 70_000})
    applyHeapSnapshot(result, root, chip, {})
    expect(result.heapSnapshotAction).toBe('exceeded')
    expect(result.heapSnapshotExceeded).toEqual(['peak'])
  })

  it('peak drift inside its wider band is ok where the retained band would trip', () => {
    // +1500 on 70000 is 2.1%: over the 1% retained band, under the 5% peak band.
    const result = fileResult({heapDelta: 3000, sysUsed: 71_500})
    writeSnapshot(root, result.file, chip, {heapDelta: 3000, sysUsed: 70_000})
    applyHeapSnapshot(result, root, chip, {})
    expect(result.heapSnapshotAction).toBe('ok')
    expect(result.heapSnapshotExceeded).toBeUndefined()
  })

  it('an entry recorded without a peak reads as stale until -u adds one', () => {
    const result = fileResult({heapDelta: 3000, sysUsed: 70_000})
    writeSnapshot(root, result.file, chip, {heapDelta: 3000})
    applyHeapSnapshot(result, root, chip, {})
    expect(result.heapSnapshotAction).toBe('stale')
    expect(result.heapSnapshotStale).toEqual(['peak'])
    expect(readSnapshot(root, result.file, chip)).toEqual({heapDelta: 3000})

    applyHeapSnapshot(result, root, chip, {updateHeapSnapshots: true})
    expect(result.heapSnapshotAction).toBe('updated')
    expect(readSnapshot(root, result.file, chip)).toEqual({heapDelta: 3000, sysUsed: 70_000})
  })

  it('a host entry never gains a peak', () => {
    const result = fileResult({heapDelta: 3000})
    writeSnapshot(root, result.file, 'simulator', {heapDelta: 3000})
    applyHeapSnapshot(result, root, 'simulator', {updateHeapSnapshots: true})
    expect(result.heapSnapshotAction).toBe('ok')
    expect(readSnapshot(root, result.file, 'simulator')).toEqual({heapDelta: 3000})
  })

  it('a file with failures leaves the snapshot alone', () => {
    const result = fileResult({heapDelta: 9000, sysUsed: 90_000, failed: 1})
    writeSnapshot(root, result.file, chip, {heapDelta: 3000, sysUsed: 70_000})
    applyHeapSnapshot(result, root, chip, {updateHeapSnapshots: true})
    expect(result.heapSnapshotAction).toBe('skipped')
    expect(readSnapshot(root, result.file, chip)).toEqual({heapDelta: 3000, sysUsed: 70_000})
  })
})

describe('exceeded rendering', () => {
  const base: TestFileResult = {
    file: '/cwd/test/a.test.ts',
    events: [],
    passed: 6,
    failed: 0,
    skipped: 0,
    todo: 0,
    duration: 1,
    heapDelta: 3010,
    heapSnapshotStored: 3000,
    sysUsed: 78_000,
    sysUsedStored: 70_000,
    heapSnapshotAction: 'exceeded',
    suites: [
      {name: 'lifecycle', retained: 2500, sysUsed: 4000},
      {name: 'over wifi', retained: 510, sysUsed: 78_000},
    ],
  }

  it('names only the figure that cleared its tolerance', () => {
    const line = formatHeapExceeded({...base, heapSnapshotExceeded: ['peak']}, 'esp32c6')
    expect(line).toContain('peak +7.8KB over 68.4KB')
    expect(line).not.toContain('retained')
  })

  it('names both when both tripped', () => {
    const line = formatHeapExceeded(
      {...base, heapDelta: 4000, heapSnapshotExceeded: ['retained', 'peak']},
      'esp32c6',
    )
    expect(line).toContain('retained +1000B over 2.9KB')
    expect(line).toContain('peak +7.8KB over 68.4KB')
  })

  it('orders the breakdown by the figure that tripped', () => {
    const byPeak = formatSuiteBreakdown({...base, heapSnapshotExceeded: ['peak']})
    expect(byPeak[0]).toContain('over wifi')
    const byRetained = formatSuiteBreakdown({...base, heapSnapshotExceeded: ['retained']})
    expect(byRetained[0]).toContain('lifecycle')
  })
})

describe('stale rendering', () => {
  const base: TestFileResult = {
    file: '/cwd/test/a.test.ts',
    events: [],
    passed: 6,
    failed: 0,
    skipped: 0,
    todo: 0,
    duration: 1,
    heapDelta: 3000,
    heapSnapshotStored: 3000,
    sysUsed: 70_000,
    heapSnapshotAction: 'stale',
  }

  it('a peak-only stale says no peak was recorded, not -0B', () => {
    const body = formatHeapStale({...base, heapSnapshotStale: ['peak']})
    expect(body).toBe('no peak recorded')
  })

  it('a retained drop reports how far under the stored figure it fell', () => {
    const body = formatHeapStale({...base, heapDelta: 2500, heapSnapshotStale: ['retained']})
    expect(body).toBe('retained -500B under 2.9KB')
  })

  it('a peak drop reports against the stored peak', () => {
    const body = formatHeapStale({
      ...base,
      sysUsed: 60_000,
      sysUsedStored: 70_000,
      heapSnapshotStale: ['peak'],
    })
    expect(body).toBe('peak -9.8KB under 68.4KB')
  })
})

describe('formatBytes', () => {
  it('shows MB with two decimals so a 64KB reserve shows on PSRAM boards', () => {
    expect(formatBytes(8.25 * 1024 * 1024)).toBe('8.25MB')
    expect(formatBytes(8.25 * 1024 * 1024 - 65536)).toBe('8.19MB')
  })
})

describe('boot line across a memReserved change', () => {
  const stored = {heapFree: 223232, systemFree: 241664, memReserved: 65536}

  it("shows the stored js figure at this run's reserve and says so", () => {
    // 16KB more reserve, 16KB less JS budget: the same device.
    const measured = {
      heapFree: stored.heapFree - 16384,
      systemFree: stored.systemFree,
      memReserved: stored.memReserved + 16384,
    }
    const line = formatBootLine({chip: 'esp32c6', measured, stored, action: 'ok'}, '-u')
    expect(line).toContain('esp32c6 free RAM at boot: js 202KB')
    expect(line).not.toContain('→')
    expect(line).toContain('stored at memReserved 64KB, shown at 80KB')
  })

  it('says nothing extra when the reserve matches', () => {
    const line = formatBootLine({chip: 'esp32c6', measured: stored, stored, action: 'ok'}, '-u')
    expect(line).not.toContain('memReserved')
  })
})

describe('runTestManifest feature gate', () => {
  let originalCwd: string
  let tempDir: string

  beforeEach(() => {
    originalCwd = process.cwd()
    tempDir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'test-gate-')))
    writeFileSync(
      pathlib.join(tempDir, 'package.json'),
      JSON.stringify({name: 'fixture', version: '0.0.0', type: 'module', main: './app/main.ts'}),
    )
    mkdirSync(pathlib.join(tempDir, 'app', 'test'), {recursive: true})
    process.chdir(tempDir)
  })

  afterEach(() => {
    process.chdir(originalCwd)
    rmSync(tempDir, {recursive: true, force: true})
  })

  /** Session that answers the gate's handshake with `ready` and marks any
   * deploy attempt with a sentinel error, so a test can tell whether the
   * gate stopped the run before the deploy. */
  function gateSession(ready: Partial<ReadyEvent>): ReplSession {
    return {
      messages$: new Subject<ReplEvent>().asObservable(),
      ready$: new Subject<ReadyEvent>().asObservable(),
      awaitReady$: () =>
        of({type: 'ready', chip: 'esp32c6', id: null, version: null, ...ready} as ReadyEvent),
      deploy() {
        throw new Error('deploy called')
      },
      restart() {},
      close() {},
    } as unknown as ReplSession
  }

  function run(session: ReplSession, file: string) {
    return runTestManifest(session, [pathlib.join(tempDir, file)], {
      minify: false,
      bytecode: false,
      envVars: [],
      envPolicy: 'compare',
      timeout: 1000,
      buildDir: pathlib.join(tempDir, '.build'),
      mikroEnv: 'test',
    })
  }

  it('skips a test file needing a feature the device lacks, without deploying', async () => {
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'ble.test.ts'), `import 'mikro/ble'\n`)
    const session = gateSession({board: 'esp32c6-generic', features: ['wifi'], protocolRev: 4})
    const [result] = await run(session, 'app/test/ble.test.ts')
    expect(result!.missing).toEqual(['ble'])
  })

  it('runs a file that loads a missing module only with import()', async () => {
    // Guards in the file decide, so it deploys.
    writeFileSync(
      pathlib.join(tempDir, 'app', 'test', 'dyn.test.ts'),
      `export async function go() {\n  return import('mikro/ble')\n}\n`,
    )
    const session = gateSession({features: [], protocolRev: 4})
    await expect(run(session, 'app/test/dyn.test.ts')).rejects.toThrow('deploy called')
  })

  it('keeps skipped files in run order', async () => {
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'a.test.ts'), `import 'mikro/wifi'\n`)
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'b.test.ts'), `import 'mikro/udp'\n`)
    const session = gateSession({features: ['ble'], protocolRev: 4})
    const results = await runTestManifest(
      session,
      ['a', 'b'].map((n) => pathlib.join(tempDir, 'app', 'test', `${n}.test.ts`)),
      {
        minify: false,
        bytecode: false,
        envVars: [],
        envPolicy: 'compare',
        timeout: 1000,
        buildDir: pathlib.join(tempDir, '.build'),
        mikroEnv: 'test',
      },
    )
    expect(results.map((r) => [pathlib.basename(r.file), r.missing])).toEqual([
      ['a.test.ts', ['wifi']],
      ['b.test.ts', ['ip']],
    ])
  })

  it('treats older firmware as having ip without listing it', async () => {
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'udp.test.ts'), `import 'mikro/udp'\n`)
    const session = gateSession({features: ['wifi'], protocolRev: 2})
    await expect(run(session, 'app/test/udp.test.ts')).rejects.toThrow('deploy called')
  })

  it('refuses the run when the config lists a feature the device lacks', async () => {
    writeFileSync(pathlib.join(tempDir, 'mikro.config.ts'), `export default {features: ['ble']}\n`)
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'plain.test.ts'), `export {}\n`)
    const session = gateSession({features: ['wifi'], protocolRev: 4})
    await expect(run(session, 'app/test/plain.test.ts')).rejects.toThrow(
      /- ble: listed under features in mikro\.config\.ts/,
    )
  })

  it('refuses the run for a config feature the device lacks even when every file would skip', async () => {
    writeFileSync(pathlib.join(tempDir, 'mikro.config.ts'), `export default {features: ['ble']}\n`)
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'ble.test.ts'), `import 'mikro/ble'\n`)
    const session = gateSession({features: ['wifi'], protocolRev: 4})
    await expect(run(session, 'app/test/ble.test.ts')).rejects.toThrow(
      /- ble: listed under features in mikro\.config\.ts/,
    )
  })

  it('skips nothing on legacy firmware (no features reported)', async () => {
    writeFileSync(pathlib.join(tempDir, 'app', 'test', 'ble.test.ts'), `import 'mikro/ble'\n`)
    const session = gateSession({})
    // Reaching the deploy sentinel proves the run went through.
    await expect(run(session, 'app/test/ble.test.ts')).rejects.toThrow('deploy called')
  })
})

describe('runTestManifestIsolated', () => {
  let originalCwd: string
  let tempDir: string

  beforeEach(() => {
    originalCwd = process.cwd()
    tempDir = realpathSync(mkdtempSync(pathlib.join(tmpdir(), 'test-isolate-')))
    writeFileSync(
      pathlib.join(tempDir, 'package.json'),
      JSON.stringify({name: 'fixture', version: '0.0.0', type: 'module', main: './app/main.ts'}),
    )
    mkdirSync(pathlib.join(tempDir, 'app', 'test'), {recursive: true})
    process.chdir(tempDir)
  })

  afterEach(() => {
    process.chdir(originalCwd)
    rmSync(tempDir, {recursive: true, force: true})
  })

  it('deploys each file on its own and checks the boot figures once', async () => {
    const names = ['a', 'b']
    const files = names.map((n) => pathlib.join(tempDir, 'app', 'test', `${n}.test.ts`))
    for (const file of files) writeFileSync(file, 'export {}\n')
    let boots = 0
    const ready = {type: 'ready', chip: 'esp32c6', id: null, version: null}
    const session = {
      awaitReady$: () => of(ready as ReadyEvent),
      // Every restart boots with 50KB less heap than the one before.
      ready$: defer(() =>
        of({...ready, heapFree: 200_000 - boots * 50_000, systemFree: 250_000} as ReadyEvent),
      ),
      messages$: defer(() =>
        of(announce(1, 1, `/app/test/${names[boots - 1]}.test.js`), runDone(), manifestDone()),
      ),
      deploy() {
        boots++
        return of({type: 'complete', deployed: true, stats: {put: 1, kept: 0}})
      },
      restart() {},
      close() {},
    } as unknown as ReplSession
    const {cb, rec} = recorder()
    const onBoot = vi.fn()

    const results = await runTestManifestIsolated(
      session,
      files,
      {
        minify: false,
        bytecode: false,
        envVars: [],
        envPolicy: 'compare',
        timeout: 1000,
        buildDir: pathlib.join(tempDir, '.build'),
        mikroEnv: 'test',
        updateHeapSnapshots: true,
      },
      {...cb, onBoot},
    )

    expect(boots).toBe(2)
    expect(rec.starts).toEqual([
      {file: files[0], index: 0},
      {file: files[1], index: 1},
    ])
    expect(results.map((r) => r.passed)).toEqual([1, 1])
    // The second boot's lower figure is neither reported nor written.
    expect(onBoot).toHaveBeenCalledOnce()
    expect(readBootSnapshot(tempDir, 'esp32c6')?.heapFree).toBe(150_000)
  })
})

// Ensure firstValueFrom is reachable in the type graph even though we
// don't use it directly — keeps the import from being eslint-pruned if
// the test is extended to exercise ready$.
void firstValueFrom
