import figures from 'figures'
import {Text} from 'ink'
import {useEffect, useState} from 'react'

import {detectPreferredPm, type PkgManager} from './pkgManager.ts'
import {rp2FlashCommands} from './rp2Boards.ts'

/** The `mikro flash --board` command of each bundled RP2 board, one a line. */
export function Rp2FlashCommands() {
  const [pm, setPm] = useState<PkgManager>('npm')
  useEffect(() => {
    detectPreferredPm().then(setPm, () => {})
  }, [])
  return (
    <>
      {rp2FlashCommands(pm).map((c) => (
        <Text key={c.command}>
          <Text color="gray">{figures.pointerSmall}</Text> <Text bold>{c.command}</Text>
          {c.description === undefined ? '' : `  ${c.description}`}
        </Text>
      ))}
    </>
  )
}
