import {Observable, Subject} from 'rxjs'
import {describe, expect, it, vi} from 'vitest'

import {createRepl, type KeyInfo, type ReplMachineState} from '../serial/replStateMachine.ts'
import type {ReplEvent, ReplSession} from '../session.ts'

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

function fakeSession() {
  const messages$ = new Subject<ReplEvent>()
  const session = {
    messages$,
    awaitReady$: () =>
      new Observable((sub) => {
        const event = {
          type: 'ready',
          chip: 'esp32c6',
          id: 'dev-1',
          features: ['matter'],
          protocolRev: 3,
        }
        messages$.next(event as ReplEvent)
        sub.next(event)
        sub.complete()
      }),
    matterDecommission: vi.fn(() => Promise.resolve('done' as const)),
    restart: vi.fn(),
  } as unknown as ReplSession
  return session
}

describe('/matter decommission', () => {
  it('waits for the device to restart by itself without sending a restart', async () => {
    const session = fakeSession()
    const repl = createRepl({session, port: '/dev/x', onEnd: () => {}, loadHistory: () => []})
    const states: ReplMachineState[] = []
    const sub = repl.state$.subscribe((state) => states.push(state))

    for (const ch of '/matter decommission') repl.keyInput(ch, NO_KEY)
    repl.keyInput('', {...NO_KEY, return: true})

    await vi.waitFor(() => expect(session.matterDecommission).toHaveBeenCalledTimes(1))
    const isRestarting = (s: ReplMachineState) =>
      s.connection.type === 'connecting' && s.connection.message === 'Restarting…'
    const isLeaving = (s: ReplMachineState) =>
      s.events.some((e) => 'text' in e && e.text.includes('leaving every home'))
    await vi.waitFor(() => expect(states.some((s) => isRestarting(s))).toBe(true))
    expect(session.restart).not.toHaveBeenCalled()
    // The decommission line is logged before the console shows "Restarting…".
    const restarting = states.find((s) => isRestarting(s))!
    expect(isLeaving(restarting)).toBe(true)
    sub.unsubscribe()
  })
})
