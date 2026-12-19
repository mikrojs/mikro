import {appendFileSync, readFileSync} from 'node:fs'
import {join} from 'node:path'

import {EMPTY, firstValueFrom, merge, type Observable, of, Subject, timer} from 'rxjs'
import {
  catchError,
  filter,
  first,
  ignoreElements,
  map,
  scan,
  shareReplay,
  startWith,
  switchMap,
  takeUntil,
  tap,
} from 'rxjs/operators'

import {rememberDeviceForPort} from '../deviceCache.ts'
import {encodeDeviceName, NAME_KV, validateDeviceName} from '../deviceName.ts'
import {describeError} from '../errorMessage.ts'
import {FirmwareIncompatibleError} from '../firmwareCompat.ts'
import {isExitKey, isKey, replKeysHelp} from '../keys.ts'
import {
  decommissionDevice,
  deviceIdOf,
  formatCodeInfo,
  type MatterResult,
  matterStatus,
  provisionDevice,
  provisionedCode,
} from '../matterOps.ts'
import {getMikroDir} from '../projectRoot.ts'
import {isIncomplete} from '../protocol.ts'
import type {ReplEvent, ReplSession} from '../session.ts'

// ── Types ──────────────────────────────────────────────────

export type ConnectionState =
  | {type: 'connecting'; message?: string}
  | {type: 'negotiating'; message?: string}
  | {type: 'reconnecting'; message?: string}
  | {type: 'ready'; chip: string | null; deviceId: string | null; firmwareVersion: string | null}
  | {type: 'error'; message: string}
  | {type: 'fallback'}

/** Structured event entries accumulated by the state machine. */
export type ReplLogEvent =
  | ReplEvent
  | {type: 'connecting'; port?: string}
  | {type: 'restarting'}
  | {type: 'input'; code: string}

export interface ReplMachineState {
  connection: ConnectionState
  port?: string
  input: string
  cursor: number
  history: string[]
  historyIdx: number
  historyDraft: string | null
  evaluating: boolean
  /** Whether eval timing is shown on result lines. Host-side toggle (`/time`);
   *  the device always reports timing, the CLI decides whether to render it. */
  showTiming: boolean
  paused: boolean
  /** Whether Ctrl+S deploys here (`mikro dev`), so `/help` lists it only then */
  deployEnabled: boolean
  ctrlCPending: boolean
  returnPending: boolean
  disabled: boolean
  deployStatus: string | null
  /** Sticky error message for the REPL footer (e.g. "Hook failed: tsc
   *  --noEmit (exit 2)"). Cleared when the next deploy cycle starts. */
  footerError: string | null
  overrideHint: string | null
  contextHint: string | null
  pendingTiming: string | null
  overlay: null | 'env'
  /** Events the console has not printed yet; printed ones live in the scrollback */
  events: ReplLogEvent[]
  /** Printed events dropped so far, so `eventsDropped + i` numbers `events[i]` */
  eventsDropped: number
  /** Times the console was cleared (`/clear`, Ctrl+L): it wipes the screen on
   *  each change */
  clears: number
  /** Number of the first event the console has not printed */
  printedUpTo: number
}

// ── Actions ────────────────────────────────────────────────

export type KeyInfo = {
  ctrl: boolean
  meta: boolean
  shift: boolean
  return: boolean
  tab: boolean
  backspace: boolean
  delete: boolean
  leftArrow: boolean
  rightArrow: boolean
  upArrow: boolean
  downArrow: boolean
  home: boolean
  end: boolean
}

export type ReplAction =
  | {type: 'key'; ch: string; key: KeyInfo}
  | {type: 'deviceEvent'; event: ReplEvent}
  | {type: 'setDisabled'; disabled: boolean}
  | {type: 'setDeployStatus'; message: string | null}
  | {type: 'setError'; message: string; suppressLogEntry?: boolean}
  | {type: 'setFooterError'; message: string | null}
  | {type: 'ctrlCTimeout'}
  | {type: 'returnResolve'}
  | {type: 'closeOverlay'}
  | {type: 'printed'; upTo: number}
  /** The host restarted the device (`send`) or the device restarts by itself. */
  | {type: 'deviceRestarting'; send: boolean}

// ── Effects ────────────────────────────────────────────────

const MATTER_COMMANDS = ['code', 'provision', 'rotate', 'decommission'] as const
const MATTER_USAGE = '/matter code | provision | rotate | decommission'
/** `status` is a bare `/matter`. */
type MatterCommand = 'status' | (typeof MATTER_COMMANDS)[number]

export type ReplEffect =
  | {type: 'eval'; code: string}
  | {type: 'directive'; code: string}
  | {type: 'setName'; name: string}
  | {type: 'unsetName'}
  | {type: 'matter'; command: MatterCommand}
  | {type: 'exit'}
  | {type: 'restart'}
  /** Re-handshake after a restart the host did not send. */
  | {type: 'awaitRestart'}
  | {type: 'end'}
  | {type: 'deploy'; force: boolean}
  | {type: 'appendHistory'; entry: string}
  | {type: 'scheduleCtrlCTimeout'}
  | {type: 'scheduleReturnResolve'}

// ── Constants ──────────────────────────────────────────────

/** All available slash commands */
const SLASH_COMMANDS = [
  '/help',
  '/name',
  '/matter',
  '/env',
  '/clear',
  '/mem',
  '/info',
  '/gc',
  '/pause',
  '/resume',
  '/time',
  '/depth',
  '/hidden',
  '/ls',
  '/cat',
  '/rm',
  '/df',
  '/du',
  '/exit',
]

/** The commands the host answers, laid out as the device's `/help` lays out
 *  its own (11 columns), so the two read as one list. */
const HOST_COMMANDS_HELP = (
  [
    ['/env', "Edit the device's environment variables"],
    ['/clear', 'Clear the console'],
    ['/time', 'Toggle eval timing'],
    [
      '/matter',
      'Show the Matter pairing code this computer gave the device; also code, provision, rotate, decommission',
    ],
    ['/name', 'Name this device: /name set NAME, or /name unset'],
  ] as const
)
  .map(([command, does]) => command.padEnd(11) + does)
  .join('\n')

/** Context hints matched against the current input. First match wins. */
const CONTEXT_HINTS: {pattern: RegExp; hint: string}[] = [
  {pattern: /^console\.\s*$/, hint: 'console.log()  console.warn()  console.error()'},
  {
    pattern: /^import\s/,
    hint: 'import {x} from "mikro/module"  Built-in modules: fs, sys, stdio',
  },
]

// Never Ctrl+D alone: some terminals take it for themselves
export const EMPTY_HINT = 'Ctrl+Q or Ctrl+D to exit  |  /help for commands'
export const NOT_READY_HINT = 'Ctrl+C or Ctrl+D to exit'
export const INPUT_HINT = 'Enter to submit  |  Ctrl+C to clear'
// Ctrl+J and not Shift+Enter: only some terminals tell that one from Enter
export const MULTILINE_HINT = 'Enter to submit  |  Ctrl+J to add a line  |  Ctrl+C to clear'

function historyFile() {
  return join(getMikroDir(), 'history.txt')
}
const HISTORY_MAX = 200

// ── Pure helpers ───────────────────────────────────────────

/** Find the line index and column for a cursor position in text */
export function cursorLocation(text: string, cursor: number) {
  const lines = text.split('\n')
  let pos = 0
  for (let i = 0; i < lines.length; i++) {
    const lineLen = lines[i]!.length
    if (cursor <= pos + lineLen) {
      return {line: i, col: cursor - pos, lineCount: lines.length}
    }
    pos += lineLen + 1
  }
  return {line: lines.length - 1, col: 0, lineCount: lines.length}
}

/** Get the start offset of a given line index */
export function lineStartOffset(text: string, lineIdx: number): number {
  let pos = 0
  const lines = text.split('\n')
  for (let i = 0; i < lineIdx && i < lines.length; i++) {
    pos += lines[i]!.length + 1
  }
  return pos
}

function resolveContextHint(input: string): string | null {
  // Slash command autocomplete: filter matching commands as you type
  if (input.startsWith('/') && !input.includes(' ') && !input.includes('\n')) {
    const matches = SLASH_COMMANDS.filter((cmd) => cmd.startsWith(input))
    if (matches.length > 0) return matches.join('  ')
    return null
  }
  return CONTEXT_HINTS.find((h) => h.pattern.test(input))?.hint ?? null
}

// ── History persistence ────────────────────────────────────

export function loadHistory(): string[] {
  try {
    return readFileSync(historyFile(), 'utf-8')
      .split('\n')
      .filter(Boolean)
      .map((line) => line.replace(/\\n/g, '\n').replace(/\\\\/g, '\\'))
      .slice(-HISTORY_MAX)
  } catch {
    return []
  }
}

export function appendHistory(entry: string) {
  try {
    const escaped = entry.replace(/\\/g, '\\\\').replace(/\n/g, '\\n')
    appendFileSync(historyFile(), escaped + '\n')
  } catch {
    // ignore write errors
  }
}

// ── Initial state ──────────────────────────────────────────

export function createInitialState(
  port?: string,
  history: string[] = [],
  deployEnabled = true,
): ReplMachineState {
  return {
    connection: {type: 'connecting'},
    port,
    input: '',
    cursor: 0,
    history,
    historyIdx: -1,
    historyDraft: null,
    evaluating: false,
    showTiming: false,
    paused: false,
    deployEnabled,
    ctrlCPending: false,
    returnPending: false,
    disabled: false,
    deployStatus: null,
    footerError: null,
    overrideHint: null,
    contextHint: null,
    pendingTiming: null,
    overlay: null,
    events: [{type: 'connecting', port}],
    eventsDropped: 0,
    clears: 0,
    printedUpTo: 0,
  }
}

// ── Reducer ────────────────────────────────────────────────

export function reduce(
  state: ReplMachineState,
  action: ReplAction,
): [ReplMachineState, ReplEffect[]] {
  const [next, effects] = reduceAction(state, action)
  return [trimEvents(next), effects]
}

/** Drop the events the console has printed */
function trimEvents(state: ReplMachineState): ReplMachineState {
  const drop = state.printedUpTo - state.eventsDropped
  if (drop <= 0) return state
  return {
    ...state,
    events: state.events.slice(drop),
    eventsDropped: state.eventsDropped + drop,
  }
}

/** Empties the console: what was printed, and what was still waiting to be. */
function clearLog(state: ReplMachineState): ReplMachineState {
  const upTo = state.eventsDropped + state.events.length
  return {...state, events: [], eventsDropped: upTo, printedUpTo: upTo, clears: state.clears + 1}
}

function reduceAction(
  state: ReplMachineState,
  action: ReplAction,
): [ReplMachineState, ReplEffect[]] {
  switch (action.type) {
    case 'deviceEvent':
      return reduceSessionEvent(state, action.event)
    case 'key':
      return reduceKey(state, action.ch, action.key)
    case 'setDisabled':
      return [
        {
          ...state,
          disabled: action.disabled,
          deployStatus: action.disabled ? state.deployStatus : null,
          // A new cycle starts fresh — clear any sticky footer error
          // from the previous cycle.
          footerError: action.disabled ? null : state.footerError,
        },
        [],
      ]
    case 'setDeployStatus':
      return [{...state, deployStatus: action.message}, []]
    case 'setFooterError':
      return [{...state, footerError: action.message}, []]
    case 'setError': {
      const connection: ConnectionState = {type: 'error', message: action.message}
      // Connection-class failures (device timeouts, link gone) opt in to
      // suppressLogEntry: the footer already renders the message with
      // the troubleshooting link, so a duplicate line in the scrollback
      // is noise. Build/deploy/hook failures always log so the full
      // diagnostic survives once a new cycle clears the footer.
      const events = action.suppressLogEntry
        ? state.events
        : [...state.events, {type: 'error', text: action.message} satisfies ReplLogEvent]
      return [{...state, connection, events}, []]
    }
    case 'ctrlCTimeout':
      if (!state.ctrlCPending) return [state, []]
      return [{...state, ctrlCPending: false, overrideHint: null}, []]
    case 'returnResolve':
      return reduceReturnResolve(state, action)
    case 'closeOverlay':
      return [{...state, overlay: null}, []]
    case 'printed':
      return [{...state, printedUpTo: Math.max(state.printedUpTo, action.upTo)}, []]
    case 'deviceRestarting':
      return restarting(state, action.send ? {type: 'restart'} : {type: 'awaitRestart'})
  }
}

function restarting(state: ReplMachineState, effect: ReplEffect): [ReplMachineState, ReplEffect[]] {
  const connection: ConnectionState = {type: 'connecting', message: 'Restarting…'}
  const event: ReplLogEvent = {type: 'restarting'}
  // The restart takes any eval in flight down with it. Drop the spinner
  // now, rather than running it under "Restarting…" and then explaining
  // the loss of a result the user just asked for.
  return [
    {
      ...state,
      connection,
      evaluating: false,
      pendingTiming: null,
      events: [...state.events, event],
    },
    [effect],
  ]
}

// ── Session event handling ─────────────────────────────────

function reduceSessionEvent(
  state: ReplMachineState,
  event: ReplEvent,
): [ReplMachineState, ReplEffect[]] {
  switch (event.type) {
    case 'ready': {
      // A MSG_READY is either the device's boot announcement or a reply to a
      // CMD_HELLO, and the frame doesn't say which, so this can't prove the
      // device rebooted. Stop waiting for the eval either way: a reboot is
      // the case where no result is ever coming (code that calls restart(),
      // deep sleep, a panic), and in the others — a rename's handshake, a
      // reconnect after light sleep — the result still renders if it lands.
      // Say so, so the input line doesn't just sit there with nothing under
      // it, on both paths: a bridge board that keeps its port open across
      // the reboot never leaves `ready`.
      const stopped: ReplLogEvent[] = state.evaluating
        ? [
            {
              type: 'info',
              text: 'Stopped waiting for a result: the device restarted or reconnected.',
            },
          ]
        : []
      if (state.connection.type === 'ready') {
        if (!state.evaluating) return [state, []]
        const events = [...state.events, ...stopped]
        return [{...state, evaluating: false, pendingTiming: null, events}, []]
      }
      const connection: ConnectionState = {
        type: 'ready',
        chip: event.chip,
        deviceId: event.id,
        firmwareVersion: event.version,
      }
      const events = [...state.events, ...stopped, event]
      return [{...state, connection, evaluating: false, pendingTiming: null, events}, []]
    }
    case 'log':
    case 'warn':
    case 'error':
    case 'info':
    case 'debug':
      return [{...state, events: [...state.events, event]}, []]
    case 'eval_error':
    case 'result': {
      // Attach the timing captured from the preceding `prompt` so it renders on
      // the result line. Empty results are kept (rendered as `undefined`).
      const entry = {...event, timing: state.pendingTiming ?? undefined}
      return [
        {...state, evaluating: false, pendingTiming: null, events: [...state.events, entry]},
        [],
      ]
    }
    case 'completions': {
      const result = event.result
      if (!result || result.items.length === 0) return [state, []]
      if (result.items.length === 1) {
        const input = result.items[0]!
        return [{...state, input, cursor: input.length}, []]
      }
      return [{...state, events: [...state.events, event]}, []]
    }
    case 'prompt': {
      // Stash timing; it's attached to the next result/error line.
      return [{...state, pendingTiming: event.timing}, []]
    }
    case 'raw':
    case 'test':
      return [{...state, events: [...state.events, event]}, []]
    case 'reconnecting': {
      // Already showing reconnecting state — drop the duplicate without
      // re-appending. The supervised session can emit this more than once
      // (each new poll cycle), and we only want one line in the footer.
      if (state.connection.type === 'reconnecting') return [state, []]
      const connection: ConnectionState = {
        type: 'reconnecting',
        message: state.port ? `Reconnecting to ${state.port}…` : 'Reconnecting…',
      }
      return [{...state, connection}, []]
    }
    case 'reconnected':
      // Informational only — the follow-up `ready` event transitions back.
      return [state, []]
    case 'disconnect': {
      if (event.error) {
        // The footer already shows the error message; appending to events
        // would duplicate it as a red scrollback line.
        const connection: ConnectionState = {type: 'error', message: event.error}
        return [{...state, connection}, []]
      }
      return [state, [{type: 'end'}]]
    }
    default:
      return [state, []]
  }
}

// ── Key handling ───────────────────────────────────────────

function reduceKey(
  state: ReplMachineState,
  ch: string,
  key: KeyInfo,
): [ReplMachineState, ReplEffect[]] {
  // Overlay active: input goes to the overlay component, not the REPL
  if (state.overlay) return [state, []]

  // Before ready: only allow exit
  if (state.connection.type !== 'ready') {
    if (isExitKey(ch, key)) return [state, [{type: 'end'}]]
    return [state, []]
  }

  // ── Control sequences ──────────────────────────────────
  if (isKey('quit', ch, key)) return [state, [{type: 'exit'}, {type: 'end'}]]

  if (isKey('restart', ch, key)) return restarting(state, {type: 'restart'})

  if (isKey('exit', ch, key) && state.input === '') {
    return [state, [{type: 'exit'}, {type: 'end'}]]
  }

  if (isKey('cancel', ch, key)) {
    return reduceCtrlC(state)
  }

  if (isKey('clear', ch, key)) {
    return [clearLog(state), []]
  }

  if (state.disabled) return [state, []]

  if (key.tab) {
    const input = state.input.slice(0, state.cursor) + '  ' + state.input.slice(state.cursor)
    return [{...state, input, cursor: state.cursor + 2}, []]
  }

  // ── Newline (Shift+Enter, Alt+Enter or Ctrl+J) ─────────
  // Only some terminals tell Shift+Enter from Enter; where Ctrl+J arrives as
  // a bare line feed, it is inserted as typed text further down.
  if ((key.return && (key.shift || key.meta)) || isKey('newline', ch, key)) {
    const input = state.input.slice(0, state.cursor) + '\n' + state.input.slice(state.cursor)
    return [{...state, input, cursor: state.cursor + 1}, []]
  }

  // ── Enter: submit (deferred for paste detection) ───────
  if (key.return) {
    return [{...state, returnPending: true}, [{type: 'scheduleReturnResolve'}]]
  }

  // ── Home / Ctrl+A ──────────────────────────────────────
  if (key.home || isKey('lineStart', ch, key)) {
    const lineStart = state.input.lastIndexOf('\n', state.cursor - 1) + 1
    return [{...state, cursor: lineStart}, []]
  }

  // ── End / Ctrl+E ───────────────────────────────────────
  if (key.end || isKey('lineEnd', ch, key)) {
    let lineEnd = state.input.indexOf('\n', state.cursor)
    if (lineEnd === -1) lineEnd = state.input.length
    return [{...state, cursor: lineEnd}, []]
  }

  // ── Alt+Left / ESC b ──────────────────────────────────
  if ((key.leftArrow && key.meta) || (key.meta && ch === 'b')) {
    let i = state.cursor - 1
    while (i > 0 && /\W/.test(state.input[i - 1]!)) i--
    while (i > 0 && /\w/.test(state.input[i - 1]!)) i--
    return [{...state, cursor: Math.max(0, i)}, []]
  }

  // ── Alt+Right / ESC f ─────────────────────────────────
  if ((key.rightArrow && key.meta) || (key.meta && ch === 'f')) {
    let i = state.cursor
    while (i < state.input.length && /\W/.test(state.input[i]!)) i++
    while (i < state.input.length && /\w/.test(state.input[i]!)) i++
    return [{...state, cursor: i}, []]
  }

  // ── Arrow keys ─────────────────────────────────────────
  if (key.leftArrow) return [{...state, cursor: Math.max(0, state.cursor - 1)}, []]
  if (key.rightArrow)
    return [{...state, cursor: Math.min(state.input.length, state.cursor + 1)}, []]
  if (key.upArrow) return [reduceUpArrow(state), []]
  if (key.downArrow) return [reduceDownArrow(state), []]

  // ── Ctrl+S — deploy what changed (Ctrl+Shift+S: every file) ───────────
  if (isKey('deploy', ch, key)) {
    return [state, [{type: 'deploy', force: isKey('fullDeploy', ch, key)}]]
  }

  // ── Alt+Backspace — delete previous word ───────────────
  if (key.backspace && key.meta) {
    let i = state.cursor - 1
    while (i > 0 && /\W/.test(state.input[i - 1]!)) i--
    while (i > 0 && /\w/.test(state.input[i - 1]!)) i--
    const wordStart = Math.max(0, i)
    if (wordStart < state.cursor) {
      const input = state.input.slice(0, wordStart) + state.input.slice(state.cursor)
      return [
        {
          ...state,
          input,
          cursor: wordStart,
          overrideHint: null,
          contextHint: resolveContextHint(input),
        },
        [],
      ]
    }
    return [state, []]
  }

  // ── Backspace ───────────────────────────────────────────
  if (key.backspace) {
    if (state.cursor > 0) {
      const input = state.input.slice(0, state.cursor - 1) + state.input.slice(state.cursor)
      return [
        {
          ...state,
          input,
          cursor: state.cursor - 1,
          overrideHint: null,
          contextHint: resolveContextHint(input),
        },
        [],
      ]
    }
    return [state, []]
  }

  // ── Delete (forward) ───────────────────────────────────
  if (key.delete) {
    if (state.cursor < state.input.length) {
      const input = state.input.slice(0, state.cursor) + state.input.slice(state.cursor + 1)
      return [
        {
          ...state,
          input,
          overrideHint: null,
          contextHint: resolveContextHint(input),
        },
        [],
      ]
    }
    return [state, []]
  }

  // ── Regular character input ────────────────────────────
  if (ch && !key.ctrl && !key.meta) {
    return reduceCharInput(state, ch)
  }

  return [state, []]
}

function reduceCtrlC(state: ReplMachineState): [ReplMachineState, ReplEffect[]] {
  if (state.input.length > 0) {
    return [
      {...state, input: '', cursor: 0, ctrlCPending: false, overrideHint: null, contextHint: null},
      [],
    ]
  }
  if (state.ctrlCPending) {
    return [state, [{type: 'exit'}, {type: 'end'}]]
  }
  return [
    {...state, ctrlCPending: true, overrideHint: 'Press Ctrl+C again, Ctrl+Q or Ctrl+D to exit'},
    [{type: 'scheduleCtrlCTimeout'}],
  ]
}

function reduceCharInput(state: ReplMachineState, ch: string): [ReplMachineState, ReplEffect[]] {
  let {input, cursor} = state

  // If Return is pending, it was a paste newline — insert \n instead of submitting
  if (state.returnPending) {
    input = input.slice(0, cursor) + '\n' + input.slice(cursor)
    cursor++
  }

  // Normalize line endings and expand tabs
  const text = ch.replace(/\r\n?/g, '\n').replace(/\t/g, '  ')
  input = input.slice(0, cursor) + text + input.slice(cursor)
  cursor += text.length

  return [
    {
      ...state,
      input,
      cursor,
      returnPending: false,
      historyIdx: -1,
      ctrlCPending: false,
      overrideHint: null,
      contextHint: resolveContextHint(input),
    },
    [],
  ]
}

function reduceUpArrow(state: ReplMachineState): ReplMachineState {
  const loc = cursorLocation(state.input, state.cursor)
  if (loc.line > 0) {
    const targetStart = lineStartOffset(state.input, loc.line - 1)
    const targetLineLen = (state.input.split('\n')[loc.line - 1] ?? '').length
    return {...state, cursor: targetStart + Math.min(loc.col, targetLineLen)}
  }
  if (state.cursor === 0 && state.history.length > 0) {
    const historyDraft = state.historyIdx < 0 ? state.input : state.historyDraft
    const idx = state.historyIdx < 0 ? state.history.length - 1 : Math.max(0, state.historyIdx - 1)
    return {...state, historyIdx: idx, historyDraft, input: state.history[idx]!, cursor: 0}
  }
  if (loc.line === 0 && state.cursor > 0) {
    return {...state, cursor: 0}
  }
  return state
}

function reduceDownArrow(state: ReplMachineState): ReplMachineState {
  const loc = cursorLocation(state.input, state.cursor)
  if (loc.line < loc.lineCount - 1) {
    const targetStart = lineStartOffset(state.input, loc.line + 1)
    const targetLineLen = (state.input.split('\n')[loc.line + 1] ?? '').length
    return {...state, cursor: targetStart + Math.min(loc.col, targetLineLen)}
  }
  if (loc.line === loc.lineCount - 1 && state.cursor < state.input.length) {
    return {...state, cursor: state.input.length}
  }
  if (state.cursor === state.input.length && state.historyIdx >= 0) {
    const idx = state.historyIdx + 1
    if (idx >= state.history.length) {
      return {
        ...state,
        historyIdx: -1,
        input: state.historyDraft ?? '',
        historyDraft: null,
        cursor: (state.historyDraft ?? '').length,
      }
    }
    return {
      ...state,
      historyIdx: idx,
      input: state.history[idx]!,
      cursor: state.history[idx]!.length,
    }
  }
  return state
}

// ── Submit ─────────────────────────────────────────────────

function reduceSubmit(state: ReplMachineState): [ReplMachineState, ReplEffect[]] {
  if (state.disabled) return [state, []]

  const value = state.input

  // Auto-continue if expression is incomplete
  if (isIncomplete(value)) {
    const input = `${value}\n`
    return [{...state, input, cursor: input.length}, []]
  }

  const code = value.trim()
  if (!code) return [state, []]

  const effects: ReplEffect[] = [{type: 'appendHistory', entry: code}]

  const resetState = {
    ...state,
    history: [...state.history, code].slice(-HISTORY_MAX),
    historyIdx: -1,
    input: '',
    cursor: 0,
  }

  if (code === '/env') {
    return [{...resetState, overlay: 'env'}, effects]
  }

  if (code === '/clear') {
    return [clearLog(resetState), effects]
  }

  if (code === '/exit') {
    return [resetState, [...effects, {type: 'exit'}, {type: 'end'}]]
  }

  // `/help` is device-answered; the host puts the keys and its own commands
  // above the device's list.
  if (code === '/help') {
    const inputEvent: ReplLogEvent = {type: 'input', code}
    const hostHelp: ReplLogEvent = {
      type: 'info',
      text: `Shortcuts:\n${replKeysHelp(state.deployEnabled)}\n\nSlash commands:\n${HOST_COMMANDS_HELP}`,
    }
    const next = {...resetState, events: [...resetState.events, inputEvent, hostHelp]}
    return [next, [...effects, {type: 'directive', code}]]
  }

  // `/time` is host-side: the device always reports timing, this toggles display.
  if (code === '/time') {
    const showTiming = !state.showTiming
    const inputEvent: ReplLogEvent = {type: 'input', code}
    const info: ReplLogEvent = {type: 'info', text: `Timing display ${showTiming ? 'on' : 'off'}`}
    const next = {...resetState, showTiming, events: [...resetState.events, inputEvent, info]}
    return [next, effects]
  }

  // `/name` is host-side (writes the device's mik.sys name), not forwarded.
  if (code === '/name' || code.startsWith('/name ')) {
    const rest = code.slice('/name'.length).trim()
    const inputEvent: ReplLogEvent = {type: 'input', code}
    const next = {...resetState, events: [...resetState.events, inputEvent]}
    if (rest === 'unset') {
      return [next, [...effects, {type: 'unsetName'}]]
    }
    // Anything but "set <name>" yields an empty name → usage message.
    const name = /^set\s+(.+)$/.exec(rest)?.[1]?.trim() ?? ''
    return [next, [...effects, {type: 'setName', name}]]
  }

  // `/matter` is host-side too: the code comes from the secret on this computer.
  if (code === '/matter' || code.startsWith('/matter ')) {
    const rest = code.slice('/matter'.length).trim()
    const inputEvent: ReplLogEvent = {type: 'input', code}
    const command = rest === '' ? 'status' : MATTER_COMMANDS.find((c) => c === rest)
    if (command === undefined) {
      const usage: ReplLogEvent = {type: 'error', text: `Usage: ${MATTER_USAGE}`}
      return [{...resetState, events: [...resetState.events, inputEvent, usage]}, effects]
    }
    const next = {...resetState, events: [...resetState.events, inputEvent]}
    return [next, [...effects, {type: 'matter', command}]]
  }

  if (!code.includes('\n') && /^\/[a-z]+(\s|$)/i.test(code)) {
    const inputEvent: ReplLogEvent = {type: 'input', code}
    const next = {...resetState, events: [...resetState.events, inputEvent]}
    if (code === '/pause') return [{...next, paused: true}, [...effects, {type: 'directive', code}]]
    if (code === '/resume')
      return [{...next, paused: false}, [...effects, {type: 'directive', code}]]
    return [next, [...effects, {type: 'directive', code}]]
  }

  // Eval: echo immediately; timing (if any) rides on the result line later.
  const inputEvent: ReplLogEvent = {type: 'input', code}
  return [
    {
      ...resetState,
      events: [...resetState.events, inputEvent],
      pendingTiming: null,
      evaluating: true,
    },
    [...effects, {type: 'eval', code}],
  ]
}

// ── Return resolve (paste detection) ───────────────────────

function reduceReturnResolve(
  state: ReplMachineState,
  _action: {type: 'returnResolve'},
): [ReplMachineState, ReplEffect[]] {
  if (!state.returnPending) return [state, []]

  // No character followed, so it was the Enter key and not a pasted newline
  return reduceSubmit({...state, returnPending: false})
}

// ── Factory ────────────────────────────────────────────────

export interface ReplHandle {
  state$: Observable<ReplMachineState>
  deploys$: Observable<{force: boolean}>
  keyInput(ch: string, key: KeyInfo): void
  setDisabled(disabled: boolean): void
  setDeployStatus(message: string | null): void
  setError(message: string, opts?: {suppressLogEntry?: boolean}): void
  /** Pin an error message in the REPL footer until the next cycle
   *  starts. Use alongside `logEvent({type:'error', …})` for errors
   *  that should remain visible after the output scrolls past. */
  setFooterError(message: string | null): void
  /** Append an entry to the REPL log pane without touching connection
   *  state. Use for CLI-originated output (e.g. predeploy hook stdout/
   *  stderr) that must survive Ink's patched stdout/stderr. */
  logEvent(event: ReplLogEvent): void
  closeOverlay(): void
  /** The console has printed every event numbered below `upTo`, so the
   *  state may drop them. */
  printed(upTo: number): void
}

const CONNECTION_TIMEOUT_MS = 15_000

export function createRepl(options: {
  session: ReplSession
  port?: string
  onEnd: () => void
  /** Connection timeout in ms (default: 15000) */
  timeout?: number
  loadHistory?: () => string[]
  saveHistory?: (entry: string) => void
  /** When false, Ctrl+S does nothing (deploy isn't meaningful in this
   *  context, e.g. `mikro console`). Defaults to true. */
  deployEnabled?: boolean
}): ReplHandle {
  const {session, port, onEnd, deployEnabled = true} = options
  const timeoutMs = options.timeout ?? CONNECTION_TIMEOUT_MS
  const loadHistoryFn = options.loadHistory ?? loadHistory
  const saveHistoryFn = options.saveHistory ?? appendHistory
  const actions$ = new Subject<ReplAction>()
  const deploys$ = new Subject<{force: boolean}>()
  const restarts$ = new Subject<void>()
  const initial = createInitialState(port, loadHistoryFn(), deployEnabled)

  // Latest name pair reported by the handshake; `/name` bumps from here.
  let deviceName: string | undefined
  let nameRev = 0

  const sessionActions$: Observable<ReplAction> = session.messages$.pipe(
    // Cache chip/deviceId on connect so the picker and `ls` can show them while
    // disconnected (the only id source for USB-UART bridge boards).
    tap((event: ReplEvent) => {
      if (event.type === 'ready') {
        // The handshake is the only read path for the name pair, so keep the
        // latest so `/name` can bump the revision without re-reading.
        //
        // Monotonic, and that has to live here rather than only at the write:
        // every ready frame runs this tap, including the fresh handshake
        // `writeName` asks for, so a plain assignment would overwrite a
        // revision this session had already bumped locally and the guard there
        // would compare two copies of the same lowered value. A device
        // reporting lower (mik.sys wiped, or a write that never landed) must
        // not drag the revision back, or the rename loses to a registry still
        // holding the higher one.
        deviceName = event.name
        nameRev = Math.max(nameRev, event.nameRev ?? 0)
        void rememberDeviceForPort(port, {
          chip: event.chip ?? undefined,
          deviceId: event.id ?? undefined,
          name: event.name ?? null,
        })
      }
    }),
    map((event: ReplEvent): ReplAction => ({type: 'deviceEvent', event})),
  )

  // Connection timeout: after the full window without a MSG_READY, give
  // up and surface an error. The troubleshooting hint is rendered by
  // ReplConsole on its own delay (see TROUBLESHOOTING_HINT_DELAY_MS), so
  // the state machine doesn't need a separate "show hint" timer.
  const ready$ = sessionActions$.pipe(
    filter((a) => a.type === 'deviceEvent' && a.event.type === 'ready'),
    first(),
  )
  const connectionTimeout$ = timer(timeoutMs).pipe(
    takeUntil(ready$),
    map((): ReplAction => ({
      type: 'setError',
      message: `Connection timed out after ${timeoutMs / 1000}s`,
      suppressLogEntry: true,
    })),
  )

  // Surface firmware-incompat errors as a setError action so the user sees
  // the actionable "run flash to update device" message. Other errors
  // (notably rxjs TimeoutError) are swallowed because connectionTimeout$
  // above handles the timeout case independently. `fresh`: a cached ready
  // (deploy --console) would end this without sending HELLO.
  const driveHandshake$ = (): Observable<ReplAction> =>
    session.awaitReady$(timeoutMs, {fresh: true}).pipe(
      ignoreElements(),
      catchError((err): Observable<ReplAction> => {
        if (err instanceof FirmwareIncompatibleError) {
          return of({type: 'setError', message: err.message})
        }
        return EMPTY
      }),
    )

  // The device's boot announcement predates this connection, so we can't
  // wait for a MSG_READY on our own. awaitReady$ polls HELLO until a fresh
  // ready arrives; we merge it as a side-effect (no actions emitted) so the
  // existing 'ready' deviceEvent flow drives the state machine.
  const handshakeDriver$ = driveHandshake$()

  // After a user-triggered restart (Ctrl+R) the device reboots and stops
  // emitting MSG_READY until something polls CMD_HELLO again. Re-subscribe
  // to awaitReady$ on each restart so the handshake resumes; without this
  // the connection state stays in 'Restarting…' forever.
  const restartHandshakeDriver$: Observable<ReplAction> = restarts$.pipe(
    switchMap(() => driveHandshake$()),
  )

  const state$ = merge(
    sessionActions$,
    actions$,
    connectionTimeout$,
    handshakeDriver$,
    restartHandshakeDriver$,
  ).pipe(
    scan((state: ReplMachineState, action: ReplAction): ReplMachineState => {
      const [nextState, effects] = reduce(state, action)
      for (const effect of effects) {
        handleEffect(effect)
      }
      return nextState
    }, initial),
    startWith(initial),
    shareReplay({bufferSize: 1, refCount: true}),
  )

  function handleEffect(effect: ReplEffect) {
    switch (effect.type) {
      case 'eval':
        session.eval(effect.code)
        break
      case 'directive':
        session.directive(effect.code)
        break
      case 'setName':
        void applyName(effect.name)
        break
      case 'unsetName':
        void applyUnname()
        break
      case 'matter':
        void applyMatter(effect.command)
        break
      case 'exit':
        session.exit()
        break
      case 'restart':
        session.restart()
        restarts$.next()
        break
      case 'awaitRestart':
        restarts$.next()
        break
      case 'end':
        onEnd()
        break
      case 'deploy':
        // When `deployEnabled` is false (e.g. `mikro console`), the Ctrl+S
        // keybind is a no-op so it doesn't feed a Subject that nothing
        // subscribes to.
        if (deployEnabled) deploys$.next({force: effect.force})
        break
      case 'appendHistory':
        saveHistoryFn(effect.entry)
        break
      case 'scheduleCtrlCTimeout':
        setTimeout(() => actions$.next({type: 'ctrlCTimeout'}), 3000)
        break
      case 'scheduleReturnResolve':
        queueMicrotask(() => actions$.next({type: 'returnResolve'}))
        break
    }
  }

  // /name and /matter feedback shows up inline as a normal log line. Deferred to a
  // microtask so synchronous callers (the empty-name usage message) don't
  // re-enter the scan reducer mid-action, which would drop the event.
  function emitLine(type: 'info' | 'error', text: string) {
    queueMicrotask(() => actions$.next({type: 'deviceEvent', event: {type, text}}))
  }

  /** Write the name pair at the next revision. Both set and clear go through
   *  here, so a clear keeps its revision and propagates to the registry. */
  async function writeName(name: string | undefined, done: string) {
    try {
      // Re-handshake first: the app keeps running during a console session and
      // can adopt a registry name mid-session, bumping the revision without the
      // host hearing about it. Writing `nameRev + 1` off the opening handshake
      // could land at or below the device's current revision, which the registry
      // reads as behind and answers by pushing the old name back.
      // `fresh` is what makes this a re-read: without it the cached opening
      // handshake is replayed and the revision below is the one we already had.
      const fresh = await firstValueFrom(session.awaitReady$(undefined, {fresh: true}))
      // Never move the revision backwards. A device whose mik.sys was wiped
      // reports a lower one, and adopting it would make this rename lose to a
      // registry still holding the higher revision.
      nameRev = Math.max(nameRev, fresh.nameRev ?? 0)
      await session.kv.set(NAME_KV, encodeDeviceName({rev: nameRev + 1, name}), 'sys')
    } catch (err) {
      emitLine('error', `Could not write the name: ${describeError(err)}`)
      return
    }
    nameRev += 1
    deviceName = name
    void rememberDeviceForPort(port, {name: name ?? null})
    emitLine('info', done)
  }

  async function applyName(rawName: string) {
    const name = rawName.trim()
    if (!name) {
      emitLine('error', 'Usage: /name set <name> | /name unset')
      return
    }
    const check = validateDeviceName(name)
    if (!check.ok) {
      emitLine('error', check.error)
      return
    }
    await writeName(name, `Named this device "${name}"`)
  }

  async function applyUnname() {
    if (deviceName === undefined) {
      emitLine('info', 'This device has no name set')
      return
    }
    await writeName(undefined, 'Cleared the name')
  }

  async function applyMatter(command: MatterCommand) {
    const report = (result: MatterResult<string>) => {
      if (result.ok) emitLine('info', result.value)
      else
        emitLine(
          'error',
          result.fix === undefined ? result.error : `${result.error}\n${result.fix}`,
        )
    }
    try {
      const ready = await firstValueFrom(session.awaitReady$())
      if (command === 'status') {
        emitLine('info', `${matterStatus(ready)}\n\n${MATTER_USAGE}`)
        return
      }
      if (command === 'code') {
        const id = deviceIdOf(ready)
        if (!id.ok) return report(id)
        const info = provisionedCode(id.value)
        return report(info.ok ? {ok: true, value: formatCodeInfo(info.value)} : info)
      }
      if (command === 'decommission') {
        const result = await decommissionDevice(session, ready)
        if (!result.ok) return report(result)
        report({
          ok: true,
          value: 'The device is leaving every home and will restart in a few seconds',
        })
        // After the line above, which emitLine queues as a microtask too.
        queueMicrotask(() => actions$.next({type: 'deviceRestarting', send: false}))
        return
      }
      const result = await provisionDevice(session, ready, command === 'rotate', () =>
        actions$.next({type: 'deviceRestarting', send: true}),
      )
      report(result.ok ? {ok: true, value: formatCodeInfo(result.value)} : result)
    } catch (err) {
      emitLine('error', describeError(err))
    }
  }

  return {
    state$,
    deploys$: deploys$.asObservable(),
    keyInput(ch: string, key: KeyInfo) {
      actions$.next({type: 'key', ch, key})
    },
    setDisabled(disabled: boolean) {
      actions$.next({type: 'setDisabled', disabled})
    },
    setDeployStatus(message: string | null) {
      actions$.next({type: 'setDeployStatus', message})
    },
    setError(message: string, opts?: {suppressLogEntry?: boolean}) {
      actions$.next({type: 'setError', message, suppressLogEntry: opts?.suppressLogEntry})
    },
    setFooterError(message: string | null) {
      actions$.next({type: 'setFooterError', message})
    },
    logEvent(event: ReplLogEvent) {
      // For non-ReplEvent log entries (e.g. `{type: 'restarting'}`) we
      // could add a dedicated action, but every caller today emits a
      // ReplEvent, so routing through deviceEvent keeps the surface
      // minimal. The reducer treats it the same as a real device event.
      if (isReplEvent(event)) {
        actions$.next({type: 'deviceEvent', event})
      }
    },
    closeOverlay() {
      actions$.next({type: 'closeOverlay'})
    },
    printed(upTo: number) {
      actions$.next({type: 'printed', upTo})
    },
  }
}

function isReplEvent(event: ReplLogEvent): event is ReplEvent {
  switch (event.type) {
    case 'connecting':
    case 'restarting':
    case 'input':
      return false
    default:
      return true
  }
}
