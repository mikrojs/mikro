import {getEsptoolPath} from '@mikrojs/esptool'
import type {InferValue} from '@optique/core/parser'
import spinners from 'cli-spinners'
import figures from 'figures'
import {Box, Text, useInput} from 'ink'
import {useEffect, useMemo, useState} from 'react'
import type {Observable} from 'rxjs'

import {type PortInfo, useDevices} from '../hooks/useDevices.ts'
import {formatDeviceList} from '../lib/deviceLabel.ts'
import {AbortQuestion, ExitKeys, useConfirmAbort} from '../lib/exitKeys.tsx'
import {plainKey} from '../lib/keys.ts'
import {
  INITIAL_SPAWN_STATE,
  ospawn,
  type Output,
  spawnErrorMessage,
  type SpawnState,
} from '../lib/ospawn.ts'
import {detectPreferredPm, mikroCommand, type PkgManager} from '../lib/pkgManager.ts'
import {RenderAndExit} from '../lib/RenderAndExit.tsx'
import {Rp2FlashCommands} from '../lib/Rp2FlashCommands.tsx'
import {Spinner} from '../lib/Spinner.tsx'
import {TroubleshootingHint} from '../lib/troubleshooting.tsx'
import {findBootselDrives, findPicotool, isMikroRp2Usb, picotoolEraseArgs} from '../lib/uf2Flash.ts'
import {useObservable} from '../lib/useObservable.ts'
import type {args} from './erase.args.ts'

type Props = {
  args: InferValue<typeof args>
}

type InitState =
  | {status: 'loading'}
  | {status: 'ready'; esptoolPath: string}
  | {status: 'error'; error: Error}

/** An RP2 board erases with picotool; `serial` picks the board. */
type Rp2State =
  | {status: 'loading'}
  | {status: 'none'}
  | {status: 'ready'; picotool: string; serial?: string}
  | {status: 'error'; error: Error}

const NO_PICOTOOL =
  'Erasing an RP2 board needs picotool, and it is not on PATH. Install it ' +
  '(https://github.com/raspberrypi/picotool, or `brew install picotool` on macOS) and run this again.'

export default function EraseCmd(props: Props) {
  const {
    args: {port, baud, yes},
  } = props
  const deviceDiscovery = useDevices()
  const devices = deviceDiscovery.status === 'success' ? deviceDiscovery.value : undefined
  const device = devices?.find((d) => (port ? d.path === port : devices.length === 1))
  // A Raspberry Pi board, or none but a mounted BOOTSEL drive: an RP2350
  const [rp2, setRp2] = useState<Rp2State>({status: 'loading'})
  useEffect(() => {
    if (devices === undefined) return
    async function check(): Promise<Rp2State> {
      const isRp2 = device
        ? isMikroRp2Usb(device)
        : devices!.length === 0 && !port && (await findBootselDrives()).length > 0
      if (!isRp2) return {status: 'none'}
      if (baud !== undefined) {
        return {
          status: 'error',
          error: new Error(
            '--baud is for esptool, and an RP2 board is erased with picotool. Drop it.',
          ),
        }
      }
      const picotool = await findPicotool()
      if (picotool === undefined) return {status: 'error', error: new Error(NO_PICOTOOL)}
      const serial = device?.serialNumber
      return {status: 'ready', picotool, ...(serial ? {serial} : {})}
    }
    check().then(setRp2, (err: unknown) => {
      const error = err instanceof Error ? err : new Error(String(err))
      setRp2({status: 'error', error})
    })
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [devices === undefined, device?.path, port, baud])

  if (rp2.status === 'loading') {
    return (
      <Text>
        <ExitKeys />
        <Spinner spinner={spinners.dots} /> Preparing…
      </Text>
    )
  }
  if (rp2.status === 'error') {
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">
          {figures.cross} {rp2.error.message}
        </Text>
      </RenderAndExit>
    )
  }
  if (rp2.status === 'ready') {
    return (
      <Rp2Erase
        picotool={rp2.picotool}
        serial={rp2.serial}
        target={device?.path}
        yes={yes === true}
      />
    )
  }
  return <DeviceErase port={port} baud={baud} yes={yes === true} />
}

/** Erase all of an RP2350's flash with picotool, which reboots a running board
 *  into BOOTSEL itself. */
function Rp2Erase(props: {picotool: string; serial?: string; target?: string; yes: boolean}) {
  const {picotool, serial, target, yes} = props
  const [confirmed, setConfirmed] = useState(yes)
  const args = useMemo(() => picotoolEraseArgs(serial), [serial])
  const label = target ?? 'the RP2350 in BOOTSEL mode'
  if (!confirmed) {
    return (
      <ConfirmErase
        port={label}
        onConfirm={() => setConfirmed(true)}
        onCancel={() => process.exit(0)}
      />
    )
  }
  return <EraseProgress tool="picotool" command={picotool} args={args} label={label} family="rp2" />
}

function DeviceErase({port, baud, yes}: {port?: string; baud?: string; yes: boolean}) {
  const baudRate = baud ? Number(baud) : 460800
  const deviceDiscovery = useDevices()
  const [initState, setInitState] = useState<InitState>({status: 'loading'})
  const [confirmed, setConfirmed] = useState(yes)

  useEffect(() => {
    getEsptoolPath().then(
      (esptoolPath) => setInitState({status: 'ready', esptoolPath}),
      (err: unknown) => {
        const error = err instanceof Error ? err : new Error(String(err))
        setInitState({status: 'error', error})
      },
    )
  }, [])

  if (initState.status === 'error') {
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">
          {figures.cross} {initState.error.message}
        </Text>
      </RenderAndExit>
    )
  }

  if (initState.status === 'loading' || deviceDiscovery.status === 'loading') {
    return (
      <Text>
        <ExitKeys />
        <Spinner spinner={spinners.dots} /> Preparing…
      </Text>
    )
  }

  const devices = deviceDiscovery.status === 'success' ? deviceDiscovery.value : ([] as PortInfo[])

  const device = port
    ? devices.find((dev) => dev.path === port)
    : devices.length === 1
      ? devices[0]
      : undefined

  if (port && !device) {
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">
          {figures.cross} Device not found: {port}
        </Text>
        {devices.length > 0 ? (
          <Box paddingTop={1} flexDirection="column">
            <Text>Connected devices:</Text>
            {formatDeviceList(devices).map((line, i) => (
              <Text key={devices[i]!.path}>{line}</Text>
            ))}
          </Box>
        ) : (
          <Text>No devices found</Text>
        )}
        <TroubleshootingHint />
      </RenderAndExit>
    )
  }

  if (!device) {
    if (devices.length === 0) {
      return (
        <RenderAndExit exitCode={1}>
          <Text color="red">{figures.cross} No devices found. Connect a device and try again.</Text>
          <TroubleshootingHint />
        </RenderAndExit>
      )
    }
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">
          {figures.cross} Multiple devices found. Use --port to specify which one:
        </Text>
        {formatDeviceList(devices).map((line, i) => (
          <Text key={devices[i]!.path}>{line}</Text>
        ))}
      </RenderAndExit>
    )
  }

  if (!confirmed) {
    return (
      <ConfirmErase
        port={device.path}
        onConfirm={() => setConfirmed(true)}
        onCancel={() => process.exit(0)}
      />
    )
  }

  return <EsptoolErase esptoolPath={initState.esptoolPath} port={device.path} baudRate={baudRate} />
}

function ConfirmErase(props: {port: string; onConfirm: () => void; onCancel: () => void}) {
  const {port, onConfirm, onCancel} = props

  useInput((input, key) => {
    if (plainKey(input, key).toLowerCase() === 'y') {
      onConfirm()
    } else {
      onCancel()
    }
  })

  return (
    <Box flexDirection="column">
      <Text color="yellow">
        {figures.warning} This will erase all flash on {port}, including firmware, filesystem, and
        configuration.
      </Text>
      <Text color="yellow">This cannot be undone.</Text>
      <Text>
        {'\n'}Continue? <Text bold>(y/N)</Text>
      </Text>
    </Box>
  )
}

function EsptoolErase(props: {esptoolPath: string; port: string; baudRate: number}) {
  const {esptoolPath, port, baudRate} = props
  const args = useMemo(
    () => ['--port', port, '--baud', String(baudRate), 'erase-flash'],
    [port, baudRate],
  )
  return (
    <EraseProgress tool="esptool" command={esptoolPath} args={args} label={port} family="esp" />
  )
}

function EraseProgress(props: {
  tool: string
  command: string
  args: string[]
  label: string
  family: 'esp' | 'rp2'
}) {
  const {tool, command, args, label, family} = props
  const abort = useMemo(() => new AbortController(), [])

  const observable = useMemo(
    (): Observable<SpawnState> => ospawn(command, args, {signal: abort.signal}),
    [command, args, abort],
  )

  const progress = useObservable(observable, INITIAL_SPAWN_STATE)
  const {output, error, completed} = progress

  // An exit key while erasing asks first, then stops it and exits
  const [aborted, setAborted] = useState(false)
  const confirmAbort = useConfirmAbort(!completed && !aborted, () => {
    abort.abort()
    setAborted(true)
  })
  useEffect(() => {
    if (aborted) process.exit(130)
  }, [aborted])

  return (
    <Box flexDirection="column">
      <Text>
        {error ? (
          <Text color="red">{figures.cross}</Text>
        ) : completed ? (
          <Text color="green">{figures.tick}</Text>
        ) : (
          <Spinner spinner={spinners.dots} />
        )}{' '}
        {completed && !error ? 'Erased' : 'Erasing'} flash on {label}
        {error ? <Text> failed</Text> : null}
      </Text>
      {outputLines(output).map((line, i) => (
        <Text key={i} color={line.type === 'err' ? 'red' : 'gray'}>
          {line.text}
        </Text>
      ))}
      {error && <Text color="red">{spawnErrorMessage(error, tool)}</Text>}
      {error && family === 'rp2' && !aborted ? (
        <Text>
          Erasing an RP2 board works only through picotool. If picotool cannot find the board, hold
          the BOOTSEL button while plugging it in and run this again.
        </Text>
      ) : null}
      {completed && !error ? <AfterErase family={family} /> : null}
      {aborted ? (
        <Text color="yellow">{figures.warning} Erasing aborted.</Text>
      ) : confirmAbort && !completed ? (
        <AbortQuestion during="erase" />
      ) : null}
    </Box>
  )
}

/** What to do next: flash firmware again. An erased RP2350 waits in BOOTSEL
 *  mode with no serial port, so it needs the board named. */
function AfterErase({family}: {family: 'esp' | 'rp2'}) {
  const [pm, setPm] = useState<PkgManager>('npm')
  useEffect(() => {
    detectPreferredPm().then(setPm, () => {})
  }, [])
  if (family === 'esp') {
    return (
      <Box paddingTop={1} paddingLeft={2}>
        <Text>
          The device has no firmware. Flash it with <Text bold>{mikroCommand(pm, 'flash')}</Text>.
        </Text>
      </Box>
    )
  }
  return (
    <Box flexDirection="column" paddingTop={1} paddingLeft={2}>
      <Text>The board has no firmware and waits in BOOTSEL mode. Flash it with one of:</Text>
      <Rp2FlashCommands />
    </Box>
  )
}

/** The tool's output as lines, with each progress bar it redraws with `\r`
 *  reduced to its last state. */
export function outputLines(output: Output[]): {type: Output['type']; text: string}[] {
  const lines: {type: Output['type']; text: string}[] = []
  let type: Output['type'] | undefined
  let text = ''
  const flush = () => {
    if (type === undefined) return
    for (const line of text.split('\n')) {
      const last = line.split('\r').findLast((part) => part.trim() !== '')
      if (last !== undefined) lines.push({type, text: last.trimEnd()})
    }
  }
  for (const chunk of output) {
    if (chunk.type !== type) {
      flush()
      type = chunk.type
      text = ''
    }
    text += textDecoder.decode(chunk.output)
  }
  flush()
  return lines
}

const textDecoder = new TextDecoder()
