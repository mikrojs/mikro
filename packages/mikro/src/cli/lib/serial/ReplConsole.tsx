import spinners from 'cli-spinners'
import figures from 'figures'
import {Box, Text, useInput, useStdout} from 'ink'
import React, {useCallback, useEffect, useLayoutEffect, useMemo, useState} from 'react'
import {auditTime} from 'rxjs'

import type {LogLevel} from '../../../_exports/index.ts'
import {EnvEditor, type EnvEditorConfig} from '../../components/EnvEditor.tsx'
import {BorderFill, TitledBox} from '../../components/TitledBox.tsx'
import {deviceDisplayName} from '../deviceName.ts'
import {logLevelAllows} from '../parseMinifier.ts'
import {Spinner} from '../Spinner.tsx'
import {TROUBLESHOOTING_HINT_DELAY_MS, TroubleshootingHint} from '../troubleshooting.tsx'
import {useObservable} from '../useObservable.ts'
import {
  createInitialState,
  EMPTY_HINT,
  INPUT_HINT,
  MULTILINE_HINT,
  NOT_READY_HINT,
  type ReplHandle,
  type ReplLogEvent,
} from './replStateMachine.ts'

export interface ReplConsoleProps {
  repl: ReplHandle
  config?: EnvEditorConfig
  /** Drop device-originated log events below this threshold. Host-side
   *  backstop for the build-time DCE, which can leak `console.debug`
   *  calls in arrow-callback positions. Defaults to `debug` (show all). */
  logLevel?: LogLevel
  /** Adds a watch-mode line to the footer above the prompt. The footer
   *  also hosts progress messages (connecting, building, deploying,
   *  checking hooks); when nothing is in progress, the watch copy is
   *  shown. `true` → "Watching for file changes…", `false` → "File
   *  watching off. Press Ctrl+S to redeploy", `undefined` → the footer
   *  only appears while something is in progress (e.g. `mikro console`,
   *  where watching doesn't apply). */
  watch?: boolean
  /** Connected device's USB serial (from the picker), used to resolve its alias
   *  for the header — reliable even for USB-UART bridge boards. */
  serialNumber?: string
}

// ── Event rendering ────────────────────────────────────────

function testEventColor(e: number, data: Record<string, unknown>): string | undefined {
  switch (e) {
    case 2:
      return 'green'
    case 3:
    case 7:
      return 'red'
    case 4:
      return 'yellow'
    case 6:
      return (data.f as number) > 0 ? 'red' : 'green'
    case 8:
      return 'gray'
    default:
      return undefined
  }
}

const deviceIdSpinner = {
  interval: 150,
  frames: [
    ' ∙∙∙●∙∙∙∙∙∙ ',
    ' ∙∙∙∙●∙∙∙∙∙ ',
    ' ∙∙∙∙∙●∙∙∙∙ ',
    ' ∙∙∙∙∙∙●∙∙∙ ',
    ' ∙∙∙∙∙●∙∙∙∙ ',
    ' ∙∙∙∙●∙∙∙∙∙ ',
    ' ∙∙∙●∙∙∙∙∙∙ ',
  ],
}

function eventColor(event: ReplLogEvent): string | undefined {
  switch (event.type) {
    case 'error':
    case 'eval_error':
    case 'disconnect':
      return 'red'
    case 'warn':
      return 'yellow'
    case 'info':
      return 'cyan'
    case 'input':
      return 'blue'
    case 'result':
      return 'green'
    case 'connecting':
    case 'restarting':
      return 'yellow'
    case 'ready':
      return 'green'
    case 'test':
      return testEventColor(event.data.e as number, event.data)
    default:
      return undefined
  }
}

function testEventText(data: Record<string, unknown>): string {
  switch (data.e) {
    case 1: // suite_start
      return String(data.s)
    case 2: // test_pass
      return `  ${figures.tick} ${data.t} (${data.d}ms)`
    case 3: // test_fail
      return `  ${figures.cross} ${data.t} (${data.d}ms)\n    ${data.m}`
    case 4: // test_skip
      return `  - ${data.t}`
    case 6: {
      // run_done
      const parts: string[] = []
      if ((data.p as number) > 0) parts.push(`${data.p} passed`)
      if ((data.f as number) > 0) parts.push(`${data.f} failed`)
      if ((data.k as number) > 0) parts.push(`${data.k} skipped`)
      return `${parts.join(', ')} (${data.d}ms)`
    }
    case 7: // beforeAll error
      return `  ${figures.cross} beforeAll: ${data.m}`
    case 8: {
      // heap
      const used = ((data.u as number) / 1024) | 0
      const total = ((data.t as number) / 1024) | 0
      const parts = [`heap: ${used}/${total}KB, free: ${total - used}KB`]
      if (typeof data.f === 'number') {
        parts.push(`sysFree: ${(data.f / 1024) | 0}KB`)
      }
      if (typeof data.mf === 'number') {
        parts.push(`sysMinFree: ${(data.mf / 1024) | 0}KB`)
      }
      return `[${parts.join(', ')}]`
    }
    default:
      return ''
  }
}

/** Radios among the firmware's features, as the connect line names them. */
const RADIO_NAMES: Record<string, string> = {wifi: 'WiFi', ble: 'BLE'}

function eventText(event: ReplLogEvent, deviceName?: string): string {
  switch (event.type) {
    case 'connecting':
      return event.port ? `Connecting to ${event.port}…` : 'Connecting…'
    case 'restarting':
      return 'Restarting…'
    case 'ready': {
      const name = deviceName ?? event.id ?? event.chip ?? 'device'
      // Chip in parens only for a real device (sim has no id, so don't repeat it).
      const radios = (event.features ?? []).flatMap((f) => RADIO_NAMES[f] ?? [])
      const detail = event.id && event.chip ? [event.chip, ...radios] : []
      const paren = detail.length > 0 ? ` (${detail.join(', ')})` : ''
      const version = event.version ? ` Mikro.js v${event.version}` : ''
      // The JS heap the app starts with, as the ESP32 boot banner used to print it.
      const heap =
        event.heapFree === undefined ? '' : `, ${Math.round(event.heapFree / 1024)} KB free heap`
      return `Connected to ${name}${paren}${version}${heap}`
    }
    case 'input':
      return event.code
    case 'raw':
      return event.text
    case 'completions':
      return event.result?.items.join('  ') ?? ''
    case 'disconnect':
      return event.error ?? 'Disconnected'
    case 'log':
    case 'warn':
    case 'error':
    case 'info':
    case 'debug':
    case 'result':
    case 'eval_error':
      return event.text
    case 'test':
      return testEventText(event.data)
    default:
      return ''
  }
}

function shouldRender(event: ReplLogEvent, logLevel: LogLevel): boolean {
  switch (event.type) {
    case 'connecting':
    case 'restarting':
    case 'prompt':
    case 'ok':
    case 'err':
    case 'checksum_result':
    case 'config_entries':
      return false
    case 'disconnect':
      return Boolean(event.error)
    case 'completions':
      return (event.result?.items.length ?? 0) > 1
    case 'raw':
      return event.text.trim().length > 0
    case 'test':
      return event.data.e !== 5 // skip suite_end
    case 'log':
    case 'warn':
    case 'error':
    case 'info':
    case 'debug':
      return logLevelAllows(logLevel, event.type)
    default:
      return true
  }
}

const INITIAL_STATE = createInitialState()

/** Erases the screen and puts the cursor at the top, as Ctrl+L does in a
 *  shell. The scrollback stays: it also holds what ran before this command. */
const CLEAR_SCREEN = '\x1b[2J\x1b[H'

/** Coalesce state updates so a burst of device lines costs one render */
const RENDER_AUDIT_MS = 16

// ── Scrollback ─────────────────────────────────────────────

/** Prints each event once by session-wide number through Ink's `Static` node
 *  (`ink-box internal_static`), since `events` drops what was printed. */
function EventLog({
  events,
  firstNumber,
  onPrinted,
  children: render,
}: {
  events: ReplLogEvent[]
  /** Session-wide number of `events[0]` */
  firstNumber: number
  /** Called after a commit with the number the log is now printed up to */
  onPrinted: (upTo: number) => void
  children: (event: ReplLogEvent, number: number) => React.ReactNode
}) {
  // Number of the next event to print
  const [next, setNext] = useState(firstNumber)
  const end = firstNumber + events.length
  const start = Math.max(next, firstNumber)
  const fresh = useMemo(() => events.slice(start - firstNumber), [events, firstNumber, start])
  useLayoutEffect(() => {
    // Advance after the commit that printed, so the next render prints nothing
    // again; Ink writes the static box's output on every render it is not empty.
    // eslint-disable-next-line react-hooks/set-state-in-effect -- same pattern as Ink's Static
    setNext(end)
    onPrinted(end)
  }, [end, onPrinted])
  return React.createElement(
    'ink-box',
    {internal_static: true, style: {position: 'absolute', flexDirection: 'column'}},
    fresh.map((event, i) => render(event, start + i)),
  )
}

// ── Component ──────────────────────────────────────────────

export function ReplConsole({
  repl,
  config,
  logLevel = 'debug',
  watch,
  serialNumber,
}: ReplConsoleProps) {
  const state$ = useMemo(() => repl.state$.pipe(auditTime(RENDER_AUDIT_MS)), [repl])
  const state = useObservable(state$, INITIAL_STATE)

  const handleCloseOverlay = useCallback(() => repl.closeOverlay(), [repl])
  const handlePrinted = useCallback((upTo: number) => repl.printed(upTo), [repl])

  useInput((ch, key) => {
    if (!state.overlay) repl.keyInput(ch, key)
  })

  // `/clear` and Ctrl+L: wipe the screen. The log below is keyed on the same
  // count, so Ink also forgets what it printed and cannot bring it back on a
  // full redraw.
  const {write} = useStdout()
  useEffect(() => {
    if (state.clears > 0) write(CLEAR_SCREEN)
  }, [state.clears, write])

  // Eval spinner (shown after 500ms of waiting for result)
  const [showEvalSpinner, setShowEvalSpinner] = useState(false)
  useEffect(() => {
    if (!state.evaluating) return
    const timer = setTimeout(() => setShowEvalSpinner(true), 500)
    return () => {
      clearTimeout(timer)
      setShowEvalSpinner(false)
    }
  }, [state.evaluating])

  // Surface the troubleshooting hint once a connect attempt drags past 8s,
  // so a stuck "Waiting for device…" footer points users at the docs.
  const [connectingTooLong, setConnectingTooLong] = useState(false)
  useEffect(() => {
    const t = state.connection.type
    if (t !== 'connecting' && t !== 'negotiating') return
    const timer = setTimeout(() => setConnectingTooLong(true), TROUBLESHOOTING_HINT_DELAY_MS)
    return () => {
      clearTimeout(timer)
      setConnectingTooLong(false)
    }
  }, [state.connection.type])

  // ── Derived render state ───────────────────────────────────
  const conn = state.connection

  // The board's name (alias or suggested), seeded by serial or the live device
  // id. Undefined for the simulator (no id), which falls back to the chip below.
  const deviceId = conn.type === 'ready' ? conn.deviceId : null
  const deviceName =
    serialNumber || deviceId ? deviceDisplayName(serialNumber, deviceId) : undefined

  if (conn.type === 'fallback') {
    return (
      <Text color="yellow">
        Device does not support protocol REPL mode. Use `mikro console --raw` for legacy mode.
      </Text>
    )
  }

  if (state.overlay === 'env' && config) {
    return <EnvEditor config={config} onClose={handleCloseOverlay} />
  }

  const isConnecting = conn.type === 'connecting' || conn.type === 'negotiating'
  const isReconnecting = conn.type === 'reconnecting'
  const isError = conn.type === 'error'

  // One footer line drives both progress and watch-mode messaging so the
  // REPL has a single "what's the dev loop doing right now" signal.
  // Priority: active work outranks sticky errors outranks watch-mode
  // idle copy. A sticky error stays pinned until the next cycle starts.
  const footer: {message: string; tone: 'busy' | 'error' | 'watching' | 'idle'} | null =
    isConnecting
      ? {
          message: conn.message ?? (state.port ? `Connecting to ${state.port}…` : 'Connecting…'),
          tone: 'busy',
        }
      : isReconnecting
        ? {
            // Subtle dim line — the disconnect was transient (light sleep,
            // brief replug); we're already polling for the port to come back.
            message: conn.message ?? 'Reconnecting…',
            tone: 'idle',
          }
        : isError
          ? {
              // Multi-line error messages (e.g. resolvePort listing several
              // matches) get clipped to the first line so the footer stays a
              // single row; the full text is in the scrollback. Single-line
              // failures (DeviceTimeoutError) pass through unchanged.
              // Watch-mode messaging is suppressed so we don't claim to be
              // "watching" when we can't actually reach the device.
              message: conn.message.split('\n')[0] || 'Disconnected from device',
              tone: 'error',
            }
          : state.disabled
            ? {message: state.deployStatus ?? 'Deploying…', tone: 'busy'}
            : state.footerError
              ? {message: state.footerError, tone: 'error'}
              : watch === true
                ? {message: 'Watching for file changes…', tone: 'watching'}
                : watch === false
                  ? {message: 'File watching off. Press Ctrl+S to redeploy', tone: 'idle'}
                  : null

  const prompt = '❯ '

  return (
    <>
      <EventLog
        key={state.clears}
        events={state.events}
        firstNumber={state.eventsDropped}
        onPrinted={handlePrinted}
      >
        {(event, index) => {
          if (!shouldRender(event, logLevel)) return null
          const text = eventText(event, deviceName)
          const color = eventColor(event)
          const isResult = event.type === 'result'
          const isDimmed = event.type === 'input' || event.type === 'debug' || isResult
          // Timing always arrives from the device; `/time` decides whether to show it.
          const timing =
            state.showTiming && (event.type === 'result' || event.type === 'eval_error')
              ? event.timing
              : undefined
          // `❯` you typed, `❮•` the value returning, `✖` an error.
          const prefix = isResult
            ? '❮• '
            : event.type === 'eval_error'
              ? `${figures.cross} `
              : event.type === 'input'
                ? prompt
                : ''
          // Empty result means the eval produced `undefined` (shown, dimmed).
          const body = isResult && text === '' ? 'undefined' : text

          return (
            <Text key={index} color={color} dimColor={isDimmed}>
              {prefix}
              {body}
              {timing ? <Text dimColor>{`   ${timing}`}</Text> : null}
            </Text>
          )
        }}
      </EventLog>

      <Box flexDirection="column" marginTop={1}>
        {footer && (
          <Text
            color={footer.tone === 'busy' ? 'magenta' : footer.tone === 'error' ? 'red' : 'gray'}
            dimColor={footer.tone === 'idle' || footer.tone === 'watching'}
          >
            {footer.tone === 'busy' ? (
              <>
                <Spinner spinner={spinners.dots} />{' '}
              </>
            ) : footer.tone === 'error' ? (
              `${figures.cross} `
            ) : footer.tone === 'watching' ? (
              <Text color="green">● </Text>
            ) : (
              ''
            )}
            {footer.message}
          </Text>
        )}
        {isConnecting && connectingTooLong && <TroubleshootingHint />}
        {isConnecting && <Text dimColor>Press Ctrl+C to cancel</Text>}
        <TitledBox
          header={
            <BorderFill
              char="─"
              color={isError || isConnecting ? 'gray' : state.disabled ? 'yellow' : 'blue'}
              dimColor={isConnecting || isError}
              justifyContent="end"
            >
              <Box gap={1} marginX={1}>
                <Box>
                  <Text dimColor>{'⌬ '}</Text>
                  <Text dimColor>Mikro.</Text>
                  <Text bold color="yellow" dimColor>
                    js
                  </Text>
                </Box>
                {conn.type === 'ready' ? (
                  <Text
                    color="black"
                    backgroundColor={conn.chip === 'simulator' ? 'magenta' : 'blue'}
                  >
                    {` ${deviceName ?? conn.chip ?? 'device'} `}
                  </Text>
                ) : conn.type === 'error' ? null : (
                  <Text color="grey">
                    <Spinner spinner={deviceIdSpinner} />
                  </Text>
                )}
              </Box>
            </BorderFill>
          }
          borderStyle="single"
          borderLeft={false}
          borderRight={false}
          borderColor={isError || isConnecting ? 'gray' : state.disabled ? 'yellow' : 'blue'}
          borderDimColor={isConnecting || isError}
          paddingLeft={1}
        >
          <Text
            color={isConnecting || isError ? 'gray' : 'blue'}
            dimColor={isConnecting || isError}
          >
            {showEvalSpinner ? (
              <>
                <Spinner spinner={spinners.dots} />{' '}
              </>
            ) : (
              prompt
            )}
          </Text>
          {state.input === '' ? (
            <Text dimColor={isConnecting || isError}>
              <Text inverse color={isConnecting || isError ? 'gray' : undefined}>
                {' '}
              </Text>
              {showEvalSpinner && <Text dimColor> Evaluating…</Text>}
            </Text>
          ) : (
            <Text color={isConnecting || isError ? 'gray' : undefined}>
              {state.input.slice(0, state.cursor)}
              <Text inverse color={isConnecting || isError ? 'gray' : undefined}>
                {state.cursor >= state.input.length
                  ? ' '
                  : state.input[state.cursor] === '\n'
                    ? ' '
                    : state.input[state.cursor]}
              </Text>
              {state.cursor < state.input.length
                ? (state.input[state.cursor] === '\n' ? '\n' : '') +
                  state.input.slice(state.cursor + 1)
                : ''}
            </Text>
          )}
        </TitledBox>
        <Text dimColor>
          {isConnecting || isError
            ? NOT_READY_HINT
            : (state.overrideHint ??
              (state.input.includes('\n') ? MULTILINE_HINT : null) ??
              (state.input === '' ? EMPTY_HINT : (state.contextHint ?? INPUT_HINT)))}
        </Text>
      </Box>
    </>
  )
}
