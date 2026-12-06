import {board} from 'mikro/sys'
import {describe, test} from 'mikro/test'

// Only built into firmware with CONFIG_MIKROJS_MATTER, and absent from the
// simulator. Skipped elsewhere so the file records nothing for that chip
// rather than a pedestal-only figure.
describe.runIf(board.features.includes('matter'))('mikro/matter', () => {
  test('import', async () => {
    await import('mikro/matter')
  })
})
