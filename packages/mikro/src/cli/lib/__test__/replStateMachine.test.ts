import {encode as encodeCbor} from 'cbor2'
import pkg from 'mikro/package.json' with {type: 'json'}
import {describe, expect, onTestFinished, test} from 'vitest'

import {buildFrame, CMD_HELLO, MSG_READY} from '../protocol.ts'
import {
  createInitialState,
  type KeyInfo,
  reduce,
  type ReplAction,
  type ReplMachineState,
} from '../serial/replStateMachine.ts'
import {connectRepl} from '../session.ts'
import type {Transport} from '../transport.ts'

const NO_KEY: KeyInfo = {
  ctrl: false,
  meta: false,
  shift: false,
  return: false,
  tab: false,
  backspace: false,
  delete: false,
  leftArrow: false,
  rightArrow: false,
  upArrow: false,
  downArrow: false,
  home: false,
  end: false,
}

function key(overrides: Partial<KeyInfo> = {}): KeyInfo {
  return {...NO_KEY, ...overrides}
}

function keyAction(ch: string, overrides: Partial<KeyInfo> = {}): ReplAction {
  return {type: 'key', ch, key: key(overrides)}
}

/** Enter, and the tick after it that tells the key from a pasted newline. */
function submit(state: ReplMachineState) {
  const [pending] = reduce(state, keyAction('', {return: true}))
  return reduce(pending, {type: 'returnResolve'})
}

function deviceEvent(event: Extract<ReplAction, {type: 'deviceEvent'}>['event']): ReplAction {
  return {type: 'deviceEvent', event}
}

function typeChars(state: ReplMachineState, text: string): ReplMachineState {
  for (const ch of text) {
    const [next] = reduce(state, keyAction(ch))
    state = next
  }
  return state
}

describe('replStateMachine', () => {
  describe('events window', () => {
    test('keeps unprinted events and drops the printed ones', () => {
      let state = createInitialState('/dev/ttyUSB0')
      for (let i = 0; i < 5; i++) {
        ;[state] = reduce(state, deviceEvent({type: 'log', text: `line ${i}`}))
      }
      // Nothing is printed yet, so nothing may be dropped
      expect(state.events).toHaveLength(6)
      expect(state.eventsDropped).toBe(0)

      // The connecting event and the first two lines are printed
      ;[state] = reduce(state, {type: 'printed', upTo: 3})
      expect(state.eventsDropped).toBe(3)
      expect(state.events[0]).toEqual({type: 'log', text: 'line 2'})

      ;[state] = reduce(state, {type: 'printed', upTo: 6})
      expect(state.events).toEqual([])
      expect(state.eventsDropped).toBe(6)
    })
  })

  describe('createInitialState', () => {
    test('creates initial state with connecting event', () => {
      const state = createInitialState('/dev/ttyUSB0')
      expect(state.connection).toEqual({type: 'connecting'})
      expect(state.input).toBe('')
      expect(state.cursor).toBe(0)
      expect(state.events).toHaveLength(1)
      expect(state.events[0]).toEqual({type: 'connecting', port: '/dev/ttyUSB0'})
    })

    test('creates initial state without port', () => {
      const state = createInitialState()
      expect(state.events[0]).toEqual({type: 'connecting', port: undefined})
    })
  })

  describe('character input', () => {
    test('inserts character at cursor', () => {
      const state = createInitialState()
      // Need to be in ready state for input to work
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next] = reduce(ready, keyAction('a'))
      expect(next.input).toBe('a')
      expect(next.cursor).toBe(1)
    })

    test('inserts at cursor position', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      // Move cursor left
      const [moved] = reduce(s, keyAction('', {leftArrow: true}))
      const [next] = reduce(moved, keyAction('x'))
      expect(next.input).toBe('abxc')
      expect(next.cursor).toBe(3)
    })
  })

  describe('cursor movement', () => {
    test('left arrow moves cursor left', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      const [next] = reduce(s, keyAction('', {leftArrow: true}))
      expect(next.cursor).toBe(2)
    })

    test('right arrow moves cursor right', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      const [moved] = reduce(s, keyAction('', {leftArrow: true}))
      const [next] = reduce(moved, keyAction('', {rightArrow: true}))
      expect(next.cursor).toBe(3)
    })

    test('left arrow does not go below 0', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next] = reduce(ready, keyAction('', {leftArrow: true}))
      expect(next.cursor).toBe(0)
    })

    test('right arrow does not go past input length', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'ab')
      const [next] = reduce(s, keyAction('', {rightArrow: true}))
      expect(next.cursor).toBe(2)
    })

    test('home moves to start of line', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      const [next] = reduce(s, keyAction('', {home: true}))
      expect(next.cursor).toBe(0)
    })

    test('end moves to end of line', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      const [moved] = reduce(s, keyAction('', {home: true}))
      const [next] = reduce(moved, keyAction('', {end: true}))
      expect(next.cursor).toBe(3)
    })
  })

  describe('backspace and delete', () => {
    test('backspace deletes character before cursor', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      const [next] = reduce(s, keyAction('', {backspace: true}))
      expect(next.input).toBe('ab')
      expect(next.cursor).toBe(2)
    })

    test('backspace at position 0 does nothing', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next] = reduce(ready, keyAction('', {backspace: true}))
      expect(next.input).toBe('')
      expect(next.cursor).toBe(0)
    })

    test('delete key deletes forward', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      // Move cursor to position 1 (after 'a')
      const [atPos1] = reduce({...s, cursor: 1}, keyAction('', {delete: true}))
      expect(atPos1.input).toBe('ac')
      expect(atPos1.cursor).toBe(1)
    })

    test('delete at end of input does nothing', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'abc')
      const [next] = reduce(s, keyAction('', {delete: true}))
      expect(next.input).toBe('abc')
      expect(next.cursor).toBe(3)
    })

    test('ctrl+s emits deploy effect without touching input', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'hello')
      const [next, effects] = reduce(s, keyAction('s', {ctrl: true}))
      expect(next.input).toBe('hello')
      expect(effects).toEqual([{type: 'deploy', force: false}])
    })

    test('ctrl+shift+s emits force-deploy effect', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [, effects] = reduce(ready, keyAction('s', {ctrl: true, shift: true}))
      expect(effects).toEqual([{type: 'deploy', force: true}])
    })
  })

  describe('submit', () => {
    test('enter submits and emits eval effect', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '1+1')
      const [next, effects] = submit(s)
      expect(next.input).toBe('')
      expect(next.evaluating).toBe(true)
      expect(next.events.at(-1)).toEqual({type: 'input', code: '1+1'})
      expect(effects).toContainEqual({type: 'eval', code: '1+1'})
      expect(effects).toContainEqual({type: 'appendHistory', entry: '1+1'})
    })

    test('submit is blocked when disabled', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '1+1')
      const [disabled] = reduce(s, {type: 'setDisabled', disabled: true})
      const [next, effects] = submit(disabled)
      expect(next.input).toBe('1+1')
      expect(effects).toEqual([])
    })

    test('empty input is not submitted', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next, effects] = submit(ready)
      expect(next.input).toBe('')
      expect(effects).toEqual([])
    })

    test('/exit emits exit and end effects', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/exit')
      const [, effects] = submit(s)
      expect(effects).toContainEqual({type: 'exit'})
      expect(effects).toContainEqual({type: 'end'})
    })

    test('command emits directive effect', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/info')
      const [next, effects] = submit(s)
      expect(effects).toContainEqual({type: 'directive', code: '/info'})
      // Command input is logged immediately
      expect(next.events.at(-1)).toEqual({type: 'input', code: '/info'})
    })

    test('/help forwards to the device, under the keys and the host-only commands', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/help')
      const [next, effects] = submit(s)
      // Still answered by the device...
      expect(effects).toContainEqual({type: 'directive', code: '/help'})
      // ...under the host's part: the keys, then its own commands, one per line.
      const last = next.events.at(-1)
      const lines = last?.type === 'info' ? last.text.split('\n') : []
      expect(lines[0]).toBe('Shortcuts:')
      expect(lines).toContain('Ctrl+R        Restart the device')
      // The device's own commands follow the host's, under the same header
      expect(lines.indexOf('Slash commands:')).toBeGreaterThan(lines.indexOf('Ctrl+Q        Exit'))
      expect(lines).toContain('/time      Toggle eval timing')
      expect(lines.at(-1)).toMatch(/^\/name {6}Name this device/)
    })

    test('/help lists Ctrl+S only where it deploys', () => {
      const help = (deployEnabled: boolean) => {
        const [ready] = reduce(
          createInitialState(undefined, [], deployEnabled),
          deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
        )
        const [next] = submit(typeChars(ready, '/help'))
        const last = next.events.at(-1)
        return last?.type === 'info' ? last.text : ''
      }
      expect(help(true)).toContain('Ctrl+S')
      expect(help(false)).not.toContain('Ctrl+S')
      expect(help(false)).toContain('Ctrl+R')
    })

    test('/clear and ctrl+l empty the log without asking the device', () => {
      const [ready] = reduce(
        createInitialState(),
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [logged] = reduce(ready, deviceEvent({type: 'log', text: 'old'}))
      const waiting = logged.eventsDropped + logged.events.length

      const [byCommand, effects] = submit(typeChars(logged, '/clear'))
      expect(byCommand.clears).toBe(1)
      expect(byCommand.events).toEqual([])
      // Later events keep their session-wide numbers
      expect(byCommand.eventsDropped).toBe(waiting)
      expect(effects.some((e) => e.type === 'directive')).toBe(false)

      const [byKey] = reduce(typeChars(byCommand, 'abc'), keyAction('l', {ctrl: true}))
      expect(byKey.clears).toBe(2)
      // The line being typed stays
      expect(byKey.input).toBe('abc')
    })

    test('/name set <name> emits a setName effect, not a directive', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/name set kitchen-sensor')
      const [next, effects] = submit(s)
      expect(effects).toContainEqual({type: 'setName', name: 'kitchen-sensor'})
      expect(effects.find((e) => e.type === 'directive')).toBeUndefined()
      // Command input is logged immediately
      expect(next.events.at(-1)).toEqual({type: 'input', code: '/name set kitchen-sensor'})
    })

    test('/matter <sub> emits a matter effect, not a directive', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next, effects] = submit(typeChars(ready, '/matter provision'))
      expect(effects).toContainEqual({type: 'matter', command: 'provision'})
      expect(effects.find((e) => e.type === 'directive')).toBeUndefined()
      expect(next.events.at(-1)).toEqual({type: 'input', code: '/matter provision'})
    })

    test('a bare /matter asks for the status, an unknown one prints the usage', () => {
      const [ready] = reduce(
        createInitialState(),
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      expect(submit(typeChars(ready, '/matter'))[1]).toContainEqual({
        type: 'matter',
        command: 'status',
      })
      const [next, effects] = submit(typeChars(ready, '/matter provision now'))
      expect(effects.find((e) => e.type === 'matter')).toBeUndefined()
      expect(next.events.at(-1)).toEqual({
        type: 'error',
        text: 'Usage: /matter code | provision | rotate | decommission',
      })
    })

    test('/name unset emits an unsetName effect', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/name unset')
      const [, effects] = submit(s)
      expect(effects).toContainEqual({type: 'unsetName'})
    })

    test('/name without set/unset emits setName with empty name (usage)', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/name')
      const [, effects] = submit(s)
      expect(effects).toContainEqual({type: 'setName', name: ''})
    })

    test('/time toggles display host-side without forwarding to the device', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      expect(ready.showTiming).toBe(false)

      const s = typeChars(ready, '/time')
      const [on, effects] = submit(s)
      expect(on.showTiming).toBe(true)
      // Host-side only: never sent to the device.
      expect(effects.find((e) => e.type === 'directive')).toBeUndefined()
      expect(on.events.at(-1)).toEqual({type: 'info', text: 'Timing display on'})

      const s2 = typeChars(on, '/time')
      const [off] = submit(s2)
      expect(off.showTiming).toBe(false)
    })

    test('/pause sets paused flag', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/pause')
      const [next] = submit(s)
      expect(next.paused).toBe(true)
    })

    test('/env sets overlay', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/env')
      const [next, effects] = submit(s)
      expect(next.overlay).toBe('env')
      expect(next.input).toBe('')
      // No directive effect - /env is handled client-side
      expect(effects.find((e) => e.type === 'directive')).toBeUndefined()
    })

    test('key input is ignored when overlay is active', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/env')
      const [overlayState] = submit(s)
      expect(overlayState.overlay).toBe('env')
      const [next] = reduce(overlayState, keyAction('a'))
      expect(next.input).toBe('')
    })

    test('closeOverlay clears overlay', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '/env')
      const [overlayState] = submit(s)
      expect(overlayState.overlay).toBe('env')
      const [next] = reduce(overlayState, {type: 'closeOverlay'})
      expect(next.overlay).toBeNull()
    })
  })

  describe('session events', () => {
    test('ready event transitions connection state', () => {
      const state = createInitialState('/dev/ttyUSB0')
      const [next] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32C6', id: 'abc', version: '0.1.0'}),
      )
      expect(next.connection).toEqual({
        type: 'ready',
        chip: 'ESP32C6',
        deviceId: 'abc',
        firmwareVersion: '0.1.0',
      })
      // ready event is logged
      expect(next.events.at(-1)).toEqual({
        type: 'ready',
        chip: 'ESP32C6',
        id: 'abc',
        version: '0.1.0',
      })
    })

    test('duplicate ready event is ignored', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const eventCount = ready.events.length
      const [next] = reduce(
        ready,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      expect(next.events.length).toBe(eventCount)
    })

    test('log events are accumulated', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next] = reduce(ready, deviceEvent({type: 'log', text: 'hello'}))
      expect(next.events.at(-1)).toEqual({type: 'log', text: 'hello'})
    })

    test('input is echoed on submit, before the result arrives', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '1+1')
      const [submitted] = submit(s)
      expect(submitted.evaluating).toBe(true)
      // Echo lands immediately — no device round-trip required.
      expect(submitted.events.find((e) => e.type === 'input')).toEqual({type: 'input', code: '1+1'})

      const [afterResult] = reduce(submitted, deviceEvent({type: 'result', text: '2'}))
      expect(afterResult.evaluating).toBe(false)
      expect(afterResult.events.at(-1)).toEqual({type: 'result', text: '2', timing: undefined})
    })

    test('empty result is kept (renders as undefined)', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'void 0')
      const [submitted] = submit(s)
      const [next] = reduce(submitted, deviceEvent({type: 'result', text: ''}))
      expect(next.events.at(-1)).toEqual({type: 'result', text: '', timing: undefined})
    })

    test('prompt timing is attached to the result line', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '1+1')
      const [submitted] = submit(s)
      // Device sends timing (prompt) just before the result.
      const [withTiming] = reduce(submitted, deviceEvent({type: 'prompt', timing: '5ms'}))
      const [next] = reduce(withTiming, deviceEvent({type: 'result', text: '2'}))
      expect(next.events.at(-1)).toEqual({type: 'result', text: '2', timing: '5ms'})
      expect(next.pendingTiming).toBeNull()
    })

    test('eval_error clears evaluating', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'bad()')
      const [submitted] = submit(s)
      const [next] = reduce(submitted, deviceEvent({type: 'eval_error', text: 'ReferenceError'}))
      expect(next.evaluating).toBe(false)
    })

    // Regression: code that restarts the device (`restart()`, deep sleep, a
    // panic) never sends a result, so the spinner used to run forever.
    test('a reconnect after a device-initiated restart clears evaluating', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, "(await import('mikro/sys')).restart()")
      const [submitted] = submit(s)
      expect(submitted.evaluating).toBe(true)

      // The device reboots: the port drops, the supervisor reconnects, and the
      // new handshake answers with a fresh MSG_READY. No result ever arrives.
      const [dropped] = reduce(submitted, deviceEvent({type: 'reconnecting'}))
      const [next] = reduce(
        dropped,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      expect(next.evaluating).toBe(false)
      expect(next.connection.type).toBe('ready')
      expect(next.events).toContainEqual({
        type: 'info',
        text: 'Stopped waiting for a result: the device restarted or reconnected.',
      })
    })

    test('a fresh ready on a surviving link clears evaluating', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'restart()')
      const [submitted] = submit(s)

      // USB-UART boards keep the link open across the reboot, so the machine
      // stays in `ready` and only sees the device's boot announcement.
      const [next] = reduce(
        submitted,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      expect(next.evaluating).toBe(false)
      expect(next.events.at(-1)).toEqual({
        type: 'info',
        text: 'Stopped waiting for a result: the device restarted or reconnected.',
      })
      // Still deduped: no second "Connected to…" line.
      expect(next.events.filter((e) => e.type === 'ready')).toHaveLength(1)
    })

    // Ctrl+R kills the eval the user was waiting on, and they asked for it,
    // so the spinner stops with the keypress rather than at the next ready.
    test('Ctrl+R clears evaluating', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'while (true) {}')
      const [submitted] = submit(s)
      expect(submitted.evaluating).toBe(true)

      const [restarting, effects] = reduce(submitted, keyAction('r', {ctrl: true}))
      expect(restarting.evaluating).toBe(false)
      expect(effects).toContainEqual({type: 'restart'})

      // The ready that ends the restart adds no line about the lost result.
      const [next] = reduce(
        restarting,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      expect(next.events.filter((e) => e.type === 'info')).toHaveLength(0)
    })

    test('completions with single item replaces input', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'cons')
      const [next] = reduce(
        s,
        deviceEvent({type: 'completions', result: {items: ['console'], prefix: 'cons'}}),
      )
      expect(next.input).toBe('console')
      expect(next.cursor).toBe(7)
    })

    test('disconnect emits end effect', () => {
      const state = createInitialState()
      const [, effects] = reduce(state, deviceEvent({type: 'disconnect'}))
      expect(effects).toContainEqual({type: 'end'})
    })
  })

  describe('ctrl+c', () => {
    test('clears input when non-empty', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'hello')
      const [next] = reduce(s, keyAction('c', {ctrl: true}))
      expect(next.input).toBe('')
      expect(next.cursor).toBe(0)
    })

    test('first ctrl+c on empty input sets pending and schedules timeout', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next, effects] = reduce(ready, keyAction('c', {ctrl: true}))
      expect(next.ctrlCPending).toBe(true)
      expect(next.overrideHint).toContain('Ctrl+C')
      expect(effects).toContainEqual({type: 'scheduleCtrlCTimeout'})
    })

    test('second ctrl+c exits', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [pending] = reduce(ready, keyAction('c', {ctrl: true}))
      const [, effects] = reduce(pending, keyAction('c', {ctrl: true}))
      expect(effects).toContainEqual({type: 'exit'})
      expect(effects).toContainEqual({type: 'end'})
    })

    test('ctrlCTimeout clears pending', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [pending] = reduce(ready, keyAction('c', {ctrl: true}))
      expect(pending.ctrlCPending).toBe(true)
      const [next] = reduce(pending, {type: 'ctrlCTimeout'})
      expect(next.ctrlCPending).toBe(false)
      expect(next.overrideHint).toBeNull()
    })
  })

  describe('restart', () => {
    test('ctrl+r emits restart effect and resets connection', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next, effects] = reduce(ready, keyAction('r', {ctrl: true}))
      expect(next.connection).toEqual({type: 'connecting', message: 'Restarting…'})
      expect(effects).toContainEqual({type: 'restart'})
      expect(next.events.at(-1)).toEqual({type: 'restarting'})
    })

    test('a device-initiated restart awaits ready without sending a restart command', () => {
      const [next, effects] = reduce(createInitialState(), {type: 'deviceRestarting', send: false})
      expect(next.connection).toEqual({type: 'connecting', message: 'Restarting…'})
      expect(effects).toEqual([{type: 'awaitRestart'}])
    })
  })

  describe('paste detection', () => {
    test('enter schedules returnResolve', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'hello')
      const [next, effects] = reduce(s, keyAction('', {return: true}))
      expect(next.returnPending).toBe(true)
      expect(effects).toContainEqual(expect.objectContaining({type: 'scheduleReturnResolve'}))
    })

    test('returnResolve on single-line submits', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, '1+1')
      const [pending] = reduce(s, keyAction('', {return: true}))
      const [next, effects] = reduce(pending, {type: 'returnResolve'})
      expect(next.returnPending).toBe(false)
      expect(next.input).toBe('')
      expect(effects).toContainEqual({type: 'eval', code: '1+1'})
    })

    test('character input during returnPending inserts newline', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'a')
      const [pending] = reduce(s, keyAction('', {return: true}))
      expect(pending.returnPending).toBe(true)
      const [next] = reduce(pending, keyAction('b'))
      expect(next.returnPending).toBe(false)
      // Newline was inserted before 'b'
      expect(next.input).toBe('a\nb')
    })
  })

  describe('history', () => {
    test('up arrow navigates history', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      // Submit some entries to build history
      let s = typeChars(ready, 'first')
      ;[s] = submit(s)
      s = typeChars(s, 'second')
      ;[s] = submit(s)

      // Now press up arrow (cursor must be at 0)
      const [next] = reduce(s, keyAction('', {upArrow: true}))
      expect(next.input).toBe('second')
      expect(next.historyIdx).toBe(next.history.length - 1)
    })

    test('down arrow after history returns to draft', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'first')
      ;[s] = submit(s)

      // Type partial, then navigate up, then down
      s = typeChars(s, 'draft')
      // Move to start for history navigation
      ;[s] = reduce(s, keyAction('', {home: true}))
      const [up] = reduce(s, keyAction('', {upArrow: true}))
      expect(up.input).toBe('first')

      // Move to end for down navigation
      const [atEnd] = reduce(up, keyAction('', {end: true}))
      const [down] = reduce(atEnd, keyAction('', {downArrow: true}))
      expect(down.input).toBe('draft')
      expect(down.historyIdx).toBe(-1)
    })
  })

  describe('before ready', () => {
    test('regular input is ignored', () => {
      const state = createInitialState()
      const [next] = reduce(state, keyAction('a'))
      expect(next.input).toBe('')
    })

    test('ctrl+d exits', () => {
      const state = createInitialState()
      const [, effects] = reduce(state, keyAction('d', {ctrl: true}))
      expect(effects).toContainEqual({type: 'end'})
    })

    test('ctrl+q exits', () => {
      const state = createInitialState()
      const [, effects] = reduce(state, keyAction('q', {ctrl: true}))
      expect(effects).toContainEqual({type: 'end'})
    })

    test('ctrl+c exits', () => {
      const state = createInitialState()
      const [, effects] = reduce(state, keyAction('c', {ctrl: true}))
      expect(effects).toContainEqual({type: 'end'})
    })
  })

  describe('setDisabled', () => {
    test('sets disabled flag', () => {
      const state = createInitialState()
      const [next] = reduce(state, {type: 'setDisabled', disabled: true})
      expect(next.disabled).toBe(true)
    })

    test('blocks input when disabled', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [disabled] = reduce(ready, {type: 'setDisabled', disabled: true})
      const [next] = reduce(disabled, keyAction('a'))
      expect(next.input).toBe('')
    })
  })

  describe('setError', () => {
    test('sets error connection state and logs error event', () => {
      const state = createInitialState()
      const [next] = reduce(state, {type: 'setError', message: 'build failed'})
      expect(next.connection).toEqual({type: 'error', message: 'build failed'})
      expect(next.events.at(-1)).toEqual({type: 'error', text: 'build failed'})
    })

    test('suppressLogEntry skips the scrollback log entry', () => {
      const state = createInitialState()
      const eventCountBefore = state.events.length
      const [next] = reduce(state, {
        type: 'setError',
        message: 'Device did not respond within 10s.',
        suppressLogEntry: true,
      })
      expect(next.connection).toEqual({
        type: 'error',
        message: 'Device did not respond within 10s.',
      })
      expect(next.events.length).toBe(eventCountBefore)
    })
  })

  describe('word navigation', () => {
    test('alt+left moves to previous word boundary', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'hello world')
      const [next] = reduce(s, keyAction('', {leftArrow: true, meta: true}))
      expect(next.cursor).toBe(6)
    })

    test('alt+right moves to next word boundary', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'hello world')
      // Move to start
      const [atStart] = reduce(s, keyAction('', {home: true}))
      const [next] = reduce(atStart, keyAction('', {rightArrow: true, meta: true}))
      expect(next.cursor).toBe(5)
    })

    test('alt+backspace deletes previous word', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'hello world')
      const [next] = reduce(s, keyAction('', {backspace: true, meta: true}))
      expect(next.input).toBe('hello ')
      expect(next.cursor).toBe(6)
    })
  })

  describe('multi-line editing', () => {
    test('shift+enter inserts newline', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'line1')
      const [next] = reduce(s, keyAction('', {return: true, shift: true}))
      expect(next.input).toBe('line1\n')
      expect(next.cursor).toBe(6)
    })

    test('up arrow moves cursor up across lines', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      // Create multi-line input: "ab\ncd" with cursor at end (pos 5)
      let s = typeChars(ready, 'ab')
      ;[s] = reduce(s, keyAction('', {return: true, shift: true}))
      s = typeChars(s, 'cd')
      expect(s.input).toBe('ab\ncd')
      expect(s.cursor).toBe(5)

      const [next] = reduce(s, keyAction('', {upArrow: true}))
      // Should move to line 0, col 2 (clamped to line length)
      expect(next.cursor).toBe(2)
    })

    test('down arrow moves cursor down across lines', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'ab')
      ;[s] = reduce(s, keyAction('', {return: true, shift: true}))
      s = typeChars(s, 'cd')
      // Move to start of first line
      ;[s] = reduce(s, keyAction('', {home: true}))
      ;[s] = reduce(s, keyAction('', {upArrow: true}))
      expect(s.cursor).toBe(0)

      const [next] = reduce(s, keyAction('', {downArrow: true}))
      // Should move to line 1, col 0
      expect(next.cursor).toBe(3)
    })

    test('down arrow on last line moves to end', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'ab')
      ;[s] = reduce(s, keyAction('', {return: true, shift: true}))
      s = typeChars(s, 'cd')
      // Move to start of second line
      ;[s] = reduce(s, keyAction('', {home: true}))
      expect(s.cursor).toBe(3)

      const [next] = reduce(s, keyAction('', {downArrow: true}))
      expect(next.cursor).toBe(5)
    })

    test('enter submits input of several lines', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'line1')
      ;[s] = reduce(s, keyAction('', {return: true, shift: true}))
      s = typeChars(s, 'line2')
      const [next, effects] = submit(s)
      expect(next.input).toBe('')
      expect(effects).toContainEqual({type: 'eval', code: 'line1\nline2'})
    })

    test('ctrl+j adds a line, as a key or as the line feed a terminal sends for it', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'a')
      ;[s] = reduce(s, keyAction('j', {ctrl: true}))
      s = typeChars(s, 'b')
      ;[s] = reduce(s, keyAction('\n'))
      expect(s.input).toBe('a\nb\n')
    })

    test('ctrl+a moves to start of current line in multi-line', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'ab')
      ;[s] = reduce(s, keyAction('', {return: true, shift: true}))
      s = typeChars(s, 'cd')
      // Cursor at end of "cd" (pos 5)
      const [next] = reduce(s, keyAction('a', {ctrl: true}))
      expect(next.cursor).toBe(3) // start of second line
    })

    test('ctrl+e moves to end of current line in multi-line', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      let s = typeChars(ready, 'ab')
      ;[s] = reduce(s, keyAction('', {return: true, shift: true}))
      s = typeChars(s, 'cd')
      // Move to start of first line
      ;[s] = reduce(s, keyAction('', {home: true}))
      ;[s] = reduce(s, keyAction('', {upArrow: true}))
      expect(s.cursor).toBe(0)

      const [next] = reduce(s, keyAction('e', {ctrl: true}))
      expect(next.cursor).toBe(2) // end of "ab"
    })
  })

  describe('tab', () => {
    test('inserts two spaces', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const s = typeChars(ready, 'x')
      const [next] = reduce(s, keyAction('', {tab: true}))
      expect(next.input).toBe('x  ')
      expect(next.cursor).toBe(3)
    })
  })

  describe('more session events', () => {
    test('raw event is logged', () => {
      const state = createInitialState()
      const [next] = reduce(state, deviceEvent({type: 'raw', text: 'boot message'}))
      expect(next.events.at(-1)).toEqual({type: 'raw', text: 'boot message'})
    })

    test('prompt event sets pendingTiming', () => {
      const state = createInitialState()
      const [next] = reduce(state, deviceEvent({type: 'prompt', timing: '3ms'}))
      expect(next.pendingTiming).toBe('3ms')
    })

    test('empty completions are ignored', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next] = reduce(
        ready,
        deviceEvent({type: 'completions', result: {items: [], prefix: ''}}),
      )
      expect(next).toBe(ready) // same reference, no change
    })

    test('multiple completions are logged', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      const [next] = reduce(
        ready,
        deviceEvent({
          type: 'completions',
          result: {items: ['console.log', 'console.warn', 'console.error'], prefix: 'console.'},
        }),
      )
      expect(next.events.at(-1)).toEqual({
        type: 'completions',
        result: {items: ['console.log', 'console.warn', 'console.error'], prefix: 'console.'},
      })
    })

    test('disconnect with error sets error state without duplicating in events', () => {
      const state = createInitialState()
      const [next] = reduce(state, deviceEvent({type: 'disconnect', error: 'device lost'}))
      expect(next.connection).toEqual({type: 'error', message: 'device lost'})
      // Footer renders the error; appending to events would duplicate it.
      expect(next.events).toEqual(state.events)
    })

    test('disconnect without error emits end', () => {
      const state = createInitialState()
      const [, effects] = reduce(state, deviceEvent({type: 'disconnect'}))
      expect(effects).toContainEqual({type: 'end'})
    })

    test('/resume clears paused flag', () => {
      const state = createInitialState()
      const [ready] = reduce(
        state,
        deviceEvent({type: 'ready', chip: 'ESP32', id: null, version: null}),
      )
      // Pause first
      let s = typeChars(ready, '/pause')
      ;[s] = submit(s)
      expect(s.paused).toBe(true)
      // Resume
      s = typeChars(s, '/resume')
      ;[s] = submit(s)
      expect(s.paused).toBe(false)
    })
  })

  describe('createRepl factory', () => {
    test('state$ emits initial state and responds to session events', async () => {
      const {Subject} = await import('rxjs')
      const messages$ = new Subject<Extract<ReplAction, {type: 'deviceEvent'}>['event']>()
      const mockSession = {
        messages$,
        eval: () => {},
        directive: () => {},
        complete: () => {},
        exit: () => {},
        restart: () => {},
        close: () => {},
        ready$: messages$,
        awaitReady$: () => messages$,
        deploy: () => messages$,
        config: {list: async () => [], set: async () => {}, delete: async () => {}},
      }

      const {createRepl: create} = await import('../serial/replStateMachine.ts')
      const repl = create({
        session: mockSession as any,
        port: '/dev/test',
        onEnd: () => {},
        loadHistory: () => [],
        saveHistory: () => {},
      })

      const states: ReplMachineState[] = []
      const sub = repl.state$.subscribe((s) => states.push(s))

      // Push a ready event
      messages$.next({type: 'ready', chip: 'ESP32', id: null, version: null})
      expect(states.length).toBeGreaterThan(0)
      expect(states.at(-1)!.connection.type).toBe('ready')

      // Key input
      repl.keyInput('a', {
        ctrl: false,
        meta: false,
        shift: false,
        return: false,
        tab: false,
        backspace: false,
        delete: false,
        leftArrow: false,
        rightArrow: false,
        upArrow: false,
        downArrow: false,
        home: false,
        end: false,
      })
      expect(states.at(-1)!.input).toBe('a')

      // setDisabled
      repl.setDisabled(true)
      expect(states.at(-1)!.disabled).toBe(true)

      // setError
      repl.setError('test error')
      expect(states.at(-1)!.connection).toEqual({type: 'error', message: 'test error'})

      sub.unsubscribe()
    })

    test('effects call session methods', async () => {
      const {Subject} = await import('rxjs')
      const messages$ = new Subject<Extract<ReplAction, {type: 'deviceEvent'}>['event']>()
      const calls: string[] = []
      const mockSession = {
        messages$,
        eval: (code: string) => calls.push(`eval:${code}`),
        directive: (code: string) => calls.push(`directive:${code}`),
        complete: () => {},
        exit: () => calls.push('exit'),
        restart: () => calls.push('restart'),
        close: () => {},
        ready$: messages$,
        awaitReady$: () => messages$,
        deploy: () => messages$,
        config: {list: async () => [], set: async () => {}, delete: async () => {}},
      }

      const {createRepl: create} = await import('../serial/replStateMachine.ts')
      const onEnd = () => calls.push('end')
      const repl = create({
        session: mockSession as any,
        port: '/dev/test',
        onEnd,
        loadHistory: () => [],
        saveHistory: () => {},
      })

      const sub = repl.state$.subscribe(() => {})

      // Get to ready state
      messages$.next({type: 'ready', chip: 'ESP32', id: null, version: null})

      // Type and submit
      repl.keyInput('1', NO_KEY)
      repl.keyInput('', {...NO_KEY, return: true})
      // Enter submits a tick later, once no pasted character has followed it
      await new Promise((resolve) => setTimeout(resolve, 0))
      expect(calls).toContain('eval:1')

      // Restart
      repl.keyInput('r', {...NO_KEY, ctrl: true})
      expect(calls).toContain('restart')

      sub.unsubscribe()
    })

    test('/name with no args surfaces the usage message inline', async () => {
      const {Subject} = await import('rxjs')
      const messages$ = new Subject<Extract<ReplAction, {type: 'deviceEvent'}>['event']>()
      const mockSession = {
        messages$,
        eval: () => {},
        directive: () => {},
        complete: () => {},
        exit: () => {},
        restart: () => {},
        close: () => {},
        ready$: messages$,
        awaitReady$: () => messages$,
        deploy: () => messages$,
        config: {list: async () => [], set: async () => {}, delete: async () => {}},
      }

      const {createRepl: create} = await import('../serial/replStateMachine.ts')
      const repl = create({
        session: mockSession as any,
        port: '/dev/test',
        onEnd: () => {},
        loadHistory: () => [],
        saveHistory: () => {},
      })

      const states: ReplMachineState[] = []
      const sub = repl.state$.subscribe((s) => states.push(s))
      messages$.next({type: 'ready', chip: 'ESP32', id: null, version: null})

      for (const ch of '/name') repl.keyInput(ch, NO_KEY)
      repl.keyInput('', {...NO_KEY, return: true})

      // emitName defers to a microtask; flush before asserting. Without that
      // deferral the usage event is dropped by re-entry into the scan reducer.
      await new Promise((resolve) => setTimeout(resolve, 0))

      const events = states.at(-1)!.events
      expect(events.some((e) => 'text' in e && /Usage: \/name/.test(e.text))).toBe(true)

      sub.unsubscribe()
    })

    test('Ctrl+R re-subscribes to awaitReady$ so a fresh ready can recover the connection', async () => {
      const {Subject, Observable} = await import('rxjs')
      const messages$ = new Subject<Extract<ReplAction, {type: 'deviceEvent'}>['event']>()
      let awaitReadySubscriptions = 0
      const mockSession = {
        messages$,
        eval: () => {},
        directive: () => {},
        complete: () => {},
        exit: () => {},
        restart: () => {},
        close: () => {},
        ready$: messages$,
        // Each subscription represents a fresh HELLO-poll cycle: the real
        // session.awaitReady$ polls CMD_HELLO until MSG_READY arrives, so
        // counting subscriptions is the closest proxy for "is the handshake
        // being driven right now?"
        awaitReady$: () =>
          new Observable(() => {
            awaitReadySubscriptions++
            return () => {}
          }),
        deploy: () => messages$,
        config: {list: async () => [], set: async () => {}, delete: async () => {}},
      }

      const {createRepl: create} = await import('../serial/replStateMachine.ts')
      const repl = create({
        session: mockSession as any,
        port: '/dev/test',
        onEnd: () => {},
        loadHistory: () => [],
        saveHistory: () => {},
      })

      const states: ReplMachineState[] = []
      const sub = repl.state$.subscribe((s) => states.push(s))

      // Initial subscription kicks awaitReady$ once on REPL start.
      expect(awaitReadySubscriptions).toBe(1)

      // Drive the device to ready.
      messages$.next({type: 'ready', chip: 'ESP32', id: null, version: null})
      expect(states.at(-1)!.connection.type).toBe('ready')

      // User hits Ctrl+R.
      repl.keyInput('r', {...NO_KEY, ctrl: true})

      // Connection drops to 'connecting' with 'Restarting…' and the handshake
      // is re-driven (otherwise the device — which only emits MSG_READY in
      // response to CMD_HELLO — would never report ready and the state would
      // be stuck on 'Restarting…' forever).
      expect(states.at(-1)!.connection).toEqual({
        type: 'connecting',
        message: 'Restarting…',
      })
      expect(awaitReadySubscriptions).toBe(2)

      // A fresh post-restart ready event flips the state back to ready.
      messages$.next({type: 'ready', chip: 'ESP32', id: null, version: null})
      expect(states.at(-1)!.connection.type).toBe('ready')

      sub.unsubscribe()
    })

    test('asks again on a session that already handshook (deploy --console)', async () => {
      const {firstValueFrom, Subject} = await import('rxjs')
      const ready = buildFrame(
        MSG_READY,
        Buffer.from(encodeCbor({chip: 'esp32s3', v: pkg.version})),
      )
      const data = new Subject<Uint8Array>()
      const written: number[] = []
      const transport: Transport = {
        write: (frame) => {
          written.push(frame[0]!)
          return Promise.resolve()
        },
        data,
        close: () => data.complete(),
      }
      const session = connectRepl(transport)
      onTestFinished(() => session.close())

      // The deploy's handshake, whose ready the session now caches.
      const deployReady = firstValueFrom(session.awaitReady$())
      data.next(ready)
      await deployReady
      written.length = 0

      const {createRepl: create} = await import('../serial/replStateMachine.ts')
      const repl = create({
        session,
        onEnd: () => {},
        loadHistory: () => [],
        saveHistory: () => {},
      })
      const states: ReplMachineState[] = []
      const sub = repl.state$.subscribe((s) => states.push(s))
      onTestFinished(() => sub.unsubscribe())

      // Nothing sends a ready unprompted after a deploy, so the REPL must ask.
      await new Promise((resolve) => setTimeout(resolve, 0))
      expect(written).toContain(CMD_HELLO)
      data.next(ready)
      expect(states.at(-1)!.connection.type).toBe('ready')
    })
  })
})
