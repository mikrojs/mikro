import {describe, expect, it} from 'vitest'

import {outputLines} from '../erase.tsx'

const out = (text: string) => ({type: 'out' as const, output: new TextEncoder().encode(text)})
const err = (text: string) => ({type: 'err' as const, output: new TextEncoder().encode(text)})

describe('outputLines', () => {
  it('keeps the last state of a progress bar redrawn with \\r, across chunks', () => {
    const lines = outputLines([
      out('Erasing:  [=     ]   1%\rErasing:  [==    ]  2'),
      out('%\rErasing:  [======]  100%\n'),
      out('Erased 4194304 bytes\n\nThe device was asked to reboot.\n'),
    ])
    expect(lines).toEqual([
      {type: 'out', text: 'Erasing:  [======]  100%'},
      {type: 'out', text: 'Erased 4194304 bytes'},
      {type: 'out', text: 'The device was asked to reboot.'},
    ])
  })

  it('keeps stderr apart from stdout', () => {
    expect(outputLines([out('a\n'), err('ERROR: no device\n'), out('b')])).toEqual([
      {type: 'out', text: 'a'},
      {type: 'err', text: 'ERROR: no device'},
      {type: 'out', text: 'b'},
    ])
  })
})
