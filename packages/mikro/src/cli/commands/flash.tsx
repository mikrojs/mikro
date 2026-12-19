import {basename} from 'node:path'

import type {InferValue} from '@optique/core/parser'
import spinners from 'cli-spinners'
import figures from 'figures'
import {Box, Text, useInput} from 'ink'
import SelectInput from 'ink-select-input'
import {useCallback, useEffect, useMemo, useState} from 'react'
import {defer, EMPTY, firstValueFrom, type Observable, of} from 'rxjs'
import {catchError, map, startWith} from 'rxjs/operators'

import {type PortInfo, useDevices} from '../hooks/useDevices.ts'
import type {BoardInfo} from '../lib/boards.ts'
import {customFirmwareOf, type DeviceBoard, genericBoardOf} from '../lib/bundledFirmware.ts'
import {formatDeviceList} from '../lib/deviceLabel.ts'
import {describeError} from '../lib/errorMessage.ts'
import {type FlasherArgs, getWriteFlashMultiArgs} from '../lib/esptool.ts'
import {AbortQuestion, ExitKeys, useConfirmAbort, useExitKeys} from '../lib/exitKeys.tsx'
import {deviceFeatures as firmwareFeatures} from '../lib/featureGate.ts'
import {
  assertFilesystemKept,
  type BoardSource,
  type EsptoolPlan,
  type ImageChoice,
  parseFeatures,
  resolveFlashPlan,
  resolveUf2Plan,
  type Uf2Plan,
} from '../lib/flashFirmware.ts'
import {formatSize} from '../lib/formatSize.ts'
import {plainKey} from '../lib/keys.ts'
import {loadMikroConfig} from '../lib/loadMikroConfig.ts'
import {INITIAL_SPAWN_STATE, ospawn, spawnErrorMessage, type SpawnState} from '../lib/ospawn.ts'
import {detectPreferredPm, mikroCommand, type PkgManager} from '../lib/pkgManager.ts'
import {type PostFlashResult, runPostFlash} from '../lib/postFlash.ts'
import {RenderAndExit} from '../lib/RenderAndExit.tsx'
import {Rp2FlashCommands} from '../lib/Rp2FlashCommands.tsx'
import {openSession} from '../lib/serial/openSession.ts'
import {Spinner} from '../lib/Spinner.tsx'
import {TroubleshootingHint} from '../lib/troubleshooting.tsx'
import {
  findBootselDrives,
  flashUf2,
  isMikroRp2Usb,
  listPorts,
  type Uf2Method,
  waitForBoardPort,
} from '../lib/uf2Flash.ts'
import {useObservable} from '../lib/useObservable.ts'
import type {args} from './flash.args.ts'

type Props = {
  args: InferValue<typeof args>
}

type InitState =
  | {status: 'loading'; message: string}
  | {status: 'choose'; boards: BoardInfo[]}
  | {
      status: 'ready'
      flasherArgs: FlasherArgs
      esptoolPath: string
      image: EsptoolPlan['image']
      board?: EsptoolPlan['board']
      chosenImage?: EsptoolPlan['chosenImage']
      warnings: string[]
      filesystemSize?: number
    }
  | {status: 'uf2'; plan: Uf2Plan}
  // No serial port and no RP2 flash; `drives` are mounted RP2350 BOOTSEL drives
  | {status: 'no-device'; drives: string[]}
  | {status: 'error'; error: Error}

const BOARD_SOURCE_LABELS: Record<BoardSource, string> = {
  detected: 'default: detected chip',
  flag: 'from --board',
  config: 'from mikro.config.ts',
  device: 'as reported by the connected device',
  dependency: 'auto: only board dependency',
  chip: "auto: only board for the device's chip",
  picked: 'picked',
}

/** Probe handshake budget, mirroring FirmwareGate: a healthy device replies
 *  to CMD_HELLO almost immediately. On timeout the flash proceeds — silent,
 *  wedged, or unflashed devices are a primary use of `mikro flash`. */
const PROBE_TIMEOUT_MS = 4000

/** The device's firmware identity (`fw`), the same when it is not the
 *  firmware bundled with this CLI (`custom`), the features it reports, and
 *  `firmware`: that identity with its version. */
type ProbeState =
  | {status: 'pending'}
  | {
      status: 'done'
      fw?: string
      custom?: string
      features?: string[]
      board?: DeviceBoard
      firmware?: {name: string; version: string}
      chip?: string
    }

const IMAGE_SOURCE_LABELS: Record<ImageChoice['source'], string> = {
  features: 'from --features',
  device: 'what the device runs now',
}

export default function FlashCmd(props: Props) {
  const {
    args: {buildDir, from, board: boardFlag, features, chip, port, baud, yes, force},
  } = props

  const mutuallyExclusive = buildDir && from
  const baudRate = baud ? Number(baud) : 460800
  const deviceDiscovery = useDevices()
  const [confirmed, setConfirmed] = useState(yes === true)
  // A board chosen in the picker when several board packages are installed
  // and neither --board nor mikro.config.ts decides.
  const [pickedBoard, setPickedBoard] = useState<string | undefined>(undefined)
  const [initState, setInitState] = useState<InitState>({
    status: 'loading',
    message: buildDir ? 'Reading build configuration…' : 'Preparing firmware…',
  })

  const devices = deviceDiscovery.status === 'success' ? deviceDiscovery.value : ([] as PortInfo[])

  const device = port
    ? devices.find((dev) => dev.path === port)
    : devices.length === 1
      ? devices[0]
      : undefined

  const devicePath = device?.path
  // The one running RP2 board among several ports, which an RP2 flash without
  // --port writes to, so it is probed like a lone device
  const rp2Ports = devices.filter((d) => isMikroRp2Usb(d))
  const rp2Device = !port && !device && rp2Ports.length === 1 ? rp2Ports[0] : undefined
  const rp2Port = rp2Device?.path
  const probed = device ?? rp2Device
  const probePath = probed?.path

  // The device's firmware identity, read before the plan: its chip detection
  // resets the device. Flashing the bundled image over custom firmware
  // silently reverts its sdkconfig and drops its native modules, so that is
  // refused unless --force; a board's image over other firmware gets a warning
  // at the prompt. --build-dir and --from are explicit choices and skip it.
  const needsProbe = !buildDir && !from && force !== true
  const [probe, setProbe] = useState<ProbeState>(
    needsProbe ? {status: 'pending'} : {status: 'done'},
  )

  useEffect(() => {
    if (!needsProbe || !probePath) return
    let cancelled = false
    const handles = openSession({port: probePath, compat: 'report'})
    handles
      .then(async (h) => {
        try {
          const ready = await firstValueFrom(h.session.awaitReady$(PROBE_TIMEOUT_MS))
          if (cancelled) return
          // Firmware below protocol rev 4 has ip and neopixel without listing them
          const features = firmwareFeatures(ready)
          setProbe({
            status: 'done',
            fw: ready.fw,
            custom: customFirmwareOf(ready),
            features: features && [...features],
            board: genericBoardOf(ready),
            chip: ready.chip ?? undefined,
            firmware:
              ready.fw !== undefined && ready.version !== null
                ? {name: ready.fw, version: ready.version}
                : undefined,
          })
        } finally {
          h.close()
        }
      })
      .catch(() => {
        // Timeout / disconnect / no reply: proceed. A device too broken to
        // identify itself is exactly what `mikro flash` recovers.
        if (!cancelled) setProbe({status: 'done'})
      })
    return () => {
      cancelled = true
      handles.then((h) => h.close()).catch(() => {})
    }
  }, [needsProbe, probePath])

  // What the device reports running, so the plan keeps its image and board,
  // and writes only what changes when that is the image it flashes
  const deviceFeatures = probe.status === 'done' ? probe.features : undefined
  const deviceBoard = probe.status === 'done' ? probe.board : undefined
  const deviceFirmware = probe.status === 'done' ? probe.firmware : undefined
  const deviceFw = probe.status === 'done' ? probe.fw : undefined
  // The chip the device reports; a device that did not answer is an RP2350
  // when it has Mikro.js's RP2 USB id, as the RP2350 is the only RP2 chip
  // mikro flashes
  const deviceChip =
    probe.status === 'done' && probe.chip !== undefined
      ? probe.chip
      : probed !== undefined && isMikroRp2Usb(probed)
        ? 'rp2350'
        : undefined
  // No serial port to flash through: a blank RP2 board, or one in BOOTSEL
  // mode, has none, and several ports need --port unless the flash is an RP2 one
  const portless = deviceDiscovery.status === 'success' && !port && !device

  useEffect(() => {
    if (mutuallyExclusive) return
    if (deviceDiscovery.status === 'loading') return
    if (!devicePath && !portless) return
    // The probe first: the plan may reset the device (chip detection).
    if (probePath && probe.status === 'pending') return

    async function init() {
      // The config board only fills in without --board, --build-dir or --from,
      // so those flags keep `mikro flash` working when the config does not
      // load. A project without a config is fine.
      const config = boardFlag || buildDir || from ? null : await loadMikroConfig(process.cwd())
      const options = {
        buildDir,
        from,
        board: boardFlag ?? pickedBoard,
        boardSource: boardFlag ? ('flag' as const) : ('picked' as const),
        configBoard: config?.board,
        features: features === undefined ? undefined : parseFeatures(features),
        chip,
        esptoolOnly: baud === undefined ? [] : ['--baud'],
        // Only an interactive run without --yes can answer the picker.
        pickBoard: process.stdin.isTTY && yes !== true,
        onProgress: (message: string) => setInitState({status: 'loading', message}),
      }
      const fromDevice = {deviceFeatures, deviceBoard, deviceFirmware, deviceChip, deviceFw}
      if (!devicePath) {
        let uf2 = await resolveUf2Plan(options)
        // An RP2 flash goes to the one RP2 port: a board's image is planned
        // again as for a lone device, so its firmware is checked
        if (uf2 !== undefined && !('choose' in uf2) && rp2Port !== undefined) {
          uf2 =
            buildDir || from
              ? {...uf2, port: rp2Port}
              : await resolveUf2Plan({...options, ...fromDevice, port: rp2Port})
        }
        if (uf2 === undefined) {
          setInitState({status: 'no-device', drives: await findBootselDrives()})
        } else if ('choose' in uf2) {
          setInitState({status: 'choose', boards: uf2.choose})
        } else {
          setInitState({status: 'uf2', plan: uf2})
        }
        return
      }
      const plan = await resolveFlashPlan({...options, ...fromDevice, port: devicePath})
      // Several installed boards for the device's chip: the plan only returns
      // a choice when a picker can answer it; headless runs get the list.
      if ('choose' in plan) {
        setInitState({status: 'choose', boards: plan.choose})
        return
      }
      if (plan.kind === 'uf2') {
        setInitState({status: 'uf2', plan})
        return
      }
      if (force !== true) {
        setInitState({status: 'loading', message: 'Checking the app filesystem…'})
        await assertFilesystemKept(plan, devicePath)
      }
      setInitState({status: 'ready', ...plan})
    }

    init().catch((err: unknown) => {
      const error = err instanceof Error ? err : new Error(String(err))
      setInitState({status: 'error', error})
    })
  }, [
    mutuallyExclusive,
    buildDir,
    from,
    boardFlag,
    pickedBoard,
    features,
    chip,
    yes,
    force,
    deviceDiscovery.status,
    devicePath,
    probePath,
    probe.status,
    deviceFeatures,
    deviceBoard,
    deviceFirmware,
    deviceChip,
    deviceFw,
    baud,
    portless,
    rp2Port,
  ])

  if (mutuallyExclusive) {
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">{figures.cross} --build-dir and --from are mutually exclusive.</Text>
      </RenderAndExit>
    )
  }

  if (initState.status === 'error') {
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">
          {figures.cross} {describeError(initState.error)}
        </Text>
      </RenderAndExit>
    )
  }

  if (deviceDiscovery.status === 'loading') {
    return (
      <Text>
        <ExitKeys />
        <Spinner spinner={spinners.dots} /> Detecting devices…
      </Text>
    )
  }

  if (port && deviceDiscovery.status === 'success' && !device) {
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

  // A UF2 plan with a port flashes the probed device; without one, another board
  const refused =
    probe.status === 'done' &&
    ((initState.status === 'ready' && initState.image === 'bundled') ||
      (initState.status === 'uf2' &&
        initState.plan.image === 'bundled' &&
        initState.plan.port !== undefined))
      ? probe.custom
      : undefined
  if (refused !== undefined) {
    return (
      <RenderAndExit exitCode={1}>
        <Text color="red">
          {figures.cross} Device is running custom firmware (&quot;{refused}&quot;).{' '}
          {initState.status === 'uf2'
            ? 'Flashing the firmware bundled with this CLI would replace it.'
            : 'Flashing the firmware bundled with this CLI would revert its sdkconfig and drop its native modules.'}
        </Text>
        <Text>
          Re-run with <Text bold>--force</Text> to overwrite it, or flash your own build with{' '}
          <Text bold>mikro flash --build-dir &lt;your-firmware-build&gt;</Text>.
        </Text>
      </RenderAndExit>
    )
  }

  if (!device && initState.status !== 'uf2' && initState.status !== 'choose') {
    if (initState.status === 'loading') {
      return (
        <Text>
          <ExitKeys />
          <Spinner spinner={spinners.dots} /> {initState.message}
        </Text>
      )
    }
    if (devices.length === 0) {
      const drives = initState.status === 'no-device' ? initState.drives : []
      return (
        <RenderAndExit exitCode={1}>
          <Text color="red">{figures.cross} No devices found. Connect a device and try again.</Text>
          {drives.length > 0 ? <BootselHint drives={drives} /> : null}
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

  if (device && probe.status === 'pending') {
    return (
      <Text>
        <ExitKeys />
        <Spinner spinner={spinners.dots} /> Checking device firmware…
      </Text>
    )
  }

  if (initState.status === 'loading') {
    return (
      <Text>
        <ExitKeys />
        <Spinner spinner={spinners.dots} /> {initState.message}
      </Text>
    )
  }

  if (initState.status === 'choose') {
    return (
      <Box flexDirection="column">
        <ExitKeys />
        <Text>Several board packages are installed. Flash firmware for:</Text>
        <SelectInput
          items={initState.boards.map((b) => ({
            label: `${b.name} (${b.chip})${b.description ? `  ${b.description}` : ''}`,
            value: b.name,
          }))}
          onSelect={(item) => {
            setInitState({status: 'loading', message: 'Preparing firmware…'})
            setPickedBoard(item.value)
          }}
        />
      </Box>
    )
  }

  // The flash plan and the probe can both refuse the flash (no firmware for
  // the chip, custom firmware, a shrinking filesystem), so they finish before
  // the prompt: asking for a go-ahead and then refusing reads as the
  // confirmation having failed.
  if (initState.status === 'uf2') {
    const {plan} = initState
    if (!confirmed) {
      return (
        <ConfirmFlash
          target={plan.port ? `the device on ${plan.port}` : 'the RP2350 board'}
          chosenImage={plan.chosenImage}
          warnings={plan.warnings}
          onConfirm={() => setConfirmed(true)}
          onCancel={() => process.exit(0)}
        />
      )
    }
    return <Uf2Progress plan={plan} warnings={yes === true ? plan.warnings : []} />
  }
  // Only a device that is there gets this far: without one the plan is a UF2 one
  if (initState.status !== 'ready' || !device) return null
  const {board} = initState
  const replaces =
    initState.image === 'board' &&
    probe.status === 'done' &&
    probe.custom !== undefined &&
    probe.fw !== (board?.firmware ?? board?.name)
      ? [`The device runs other firmware ("${probe.fw}"), which this replaces with ${board?.name}.`]
      : []
  // Also for the generic firmware: the device's board name goes with it
  const renames =
    probe.status === 'done' && probe.board !== undefined && probe.board.name !== board?.name
      ? [
          `The device runs ${probe.board.firmware} as ${probe.board.name}, which this replaces with ${board?.name}.`,
        ]
      : []
  const warnings = [...replaces, ...renames, ...initState.warnings]

  if (!confirmed) {
    return (
      <ConfirmFlash
        target={`the device on ${device.path}`}
        flashSize={initState.flasherArgs.flashSize}
        filesystemSize={initState.filesystemSize}
        chosenImage={initState.chosenImage}
        warnings={warnings}
        onConfirm={() => setConfirmed(true)}
        onCancel={() => process.exit(0)}
      />
    )
  }

  const {flasherArgs, esptoolPath} = initState

  return (
    <FlashProgress
      esptoolPath={esptoolPath}
      flasherArgs={flasherArgs}
      port={device.path}
      baudRate={baudRate}
      board={board}
      chosenImage={initState.chosenImage}
      // Warnings were shown at the prompt, unless --yes skipped it.
      warnings={yes === true ? warnings : []}
    />
  )
}

/** What the plan and the probe noticed: shown before the go-ahead. */
function Warnings(props: {warnings: string[]}) {
  return (
    <>
      {props.warnings.map((warning) => (
        <Text key={warning} color="yellow">
          {figures.warning} {warning}
        </Text>
      ))}
    </>
  )
}

/** A mounted BOOTSEL drive needs its board named: RP2 images are per board. */
function BootselHint(props: {drives: string[]}) {
  return (
    <Box flexDirection="column" paddingTop={1}>
      <Text>
        An RP2350 in BOOTSEL mode is mounted at {props.drives.join(', ')}. Flash it with one of:
      </Text>
      <Box flexDirection="column" paddingLeft={2}>
        <Rp2FlashCommands />
      </Box>
    </Box>
  )
}

function ConfirmFlash(props: {
  /** What is flashed: "the device on <port>". */
  target: string
  flashSize?: string
  filesystemSize?: number
  chosenImage?: ImageChoice
  warnings: string[]
  onConfirm: () => void
  onCancel: () => void
}) {
  const {target, flashSize, filesystemSize, chosenImage, warnings, onConfirm, onCancel} = props

  useInput((input, key) => {
    if (plainKey(input, key).toLowerCase() === 'y') {
      onConfirm()
    } else {
      onCancel()
    }
  })

  return (
    <Box flexDirection="column">
      <Warnings warnings={warnings} />
      <Text color="yellow">
        {figures.warning} This will flash new firmware to {target}, overwriting the existing
        firmware.
      </Text>
      {chosenImage ? (
        <Text>
          Image: {chosenImage.name} ({IMAGE_SOURCE_LABELS[chosenImage.source]})
        </Text>
      ) : null}
      {filesystemSize === undefined ? null : (
        <Text>
          App filesystem: {formatSize(filesystemSize)} ({flashSize} flash)
        </Text>
      )}
      <Text>
        {'\n'}Continue? <Text bold>(y/N)</Text>
      </Text>
    </Box>
  )
}

/** The board flashed, its image, and what the plan noticed. */
function BoardSummary(props: {
  board?: EsptoolPlan['board']
  chosenImage?: ImageChoice
  warnings: string[]
}) {
  const {board, chosenImage, warnings} = props
  if (!board) return null
  return (
    <Box paddingLeft={2} flexDirection="column">
      <Text color="gray">
        board: {board.name} ({BOARD_SOURCE_LABELS[board.source]})
      </Text>
      {board.firmware !== undefined ? (
        <Text color="gray">firmware: {board.firmware}, with the board&apos;s name</Text>
      ) : null}
      {chosenImage ? (
        <Text color="gray">
          image: {chosenImage.name} ({IMAGE_SOURCE_LABELS[chosenImage.source]})
        </Text>
      ) : null}
      {board.source === 'picked' ? (
        <Text color="gray">
          add board: &apos;{board.name}&apos; to mikro.config.ts, or pass --board, to skip the
          prompt
        </Text>
      ) : null}
      <Warnings warnings={warnings} />
    </Box>
  )
}

type PostFlashState =
  | {status: 'idle'}
  | {status: 'running'}
  | {status: 'done'; result: PostFlashResult}
  | {status: 'failed'; message: string}

/**
 * After a successful flash: reconnect once the device reboots to prove the
 * image runs, and seed a name while we're the one provisioning it.
 * Best-effort: the flash has already succeeded, so a failure here is a
 * warning and never changes the exit code. `connect` runs once `success`.
 */
function AfterFlash(props: {success: boolean; connect: () => Promise<PostFlashResult>}) {
  const {success, connect} = props
  const [pm, setPm] = useState<PkgManager>('npm')
  useEffect(() => {
    detectPreferredPm().then(setPm, () => {})
  }, [])
  const devCommand = mikroCommand(pm, 'dev')
  const consoleCommand = mikroCommand(pm, 'console')

  // `defer` so the connect starts on subscribe, not during render.
  const postFlashObservable = useMemo(
    (): Observable<PostFlashState> =>
      success
        ? defer(connect).pipe(
            map((result): PostFlashState => ({status: 'done', result})),
            catchError((err: unknown) =>
              of<PostFlashState>({
                status: 'failed',
                message: err instanceof Error ? err.message : String(err),
              }),
            ),
            startWith<PostFlashState>({status: 'running'}),
          )
        : EMPTY,
    [success, connect],
  )
  const postFlash = useObservable(postFlashObservable, {status: 'idle'} as PostFlashState)
  useExitKeys(postFlash.status === 'running')

  return (
    <>
      {success && postFlash.status !== 'idle' ? (
        <Text>
          {postFlash.status === 'running' ? (
            <Spinner spinner={spinners.dots} />
          ) : postFlash.status === 'done' ? (
            <Text color="green">{figures.tick}</Text>
          ) : (
            <Text color="yellow">{figures.warning}</Text>
          )}{' '}
          {postFlash.status === 'running'
            ? 'Waiting for the device to boot…'
            : postFlash.status === 'done'
              ? `Booted ${postFlash.result.name ?? 'device'}${
                  postFlash.result.firmware ? ` (firmware ${postFlash.result.firmware})` : ''
                }${postFlash.result.seeded ? ' · named this device' : ''}`
              : `Flashed, but the device did not respond: ${postFlash.message}`}
        </Text>
      ) : null}
      {postFlash.status === 'done' && postFlash.result.nameUnreadable ? (
        <Text color="yellow">
          {'  '}
          {figures.warning} This device has a stored name that could not be read, so it was left
          alone. Set one with <Text bold>mikro name set &lt;name&gt;</Text>.
        </Text>
      ) : null}
      {success ? (
        <Box flexDirection="column" paddingTop={1} paddingLeft={2}>
          <Text>Next, in the project:</Text>
          <Text>
            <Text color="gray">{figures.pointerSmall}</Text>{' '}
            <Text bold>{devCommand.padEnd(consoleCommand.length)}</Text> runs the app and redeploys
            it on every save
          </Text>
          <Text>
            <Text color="gray">{figures.pointerSmall}</Text> <Text bold>{consoleCommand}</Text>{' '}
            opens a prompt for running JavaScript on the device
          </Text>
        </Box>
      ) : null}
    </>
  )
}

function FlashProgress(props: {
  esptoolPath: string
  flasherArgs: FlasherArgs
  port: string
  baudRate: number
  board?: EsptoolPlan['board']
  chosenImage?: ImageChoice
  /** Empty when the prompt already showed them. */
  warnings: string[]
}) {
  const {esptoolPath, flasherArgs, port, baudRate, board, chosenImage, warnings} = props
  const abort = useMemo(() => new AbortController(), [])

  const observable = useMemo((): Observable<SpawnState> => {
    const esptoolArgs = getWriteFlashMultiArgs({
      chip: flasherArgs.chip,
      port,
      baudRate,
      before: flasherArgs.before,
      after: flasherArgs.after,
      flashMode: flasherArgs.flashMode,
      flashSize: flasherArgs.flashSize,
      files: flasherArgs.files,
    })

    return ospawn(esptoolPath, esptoolArgs, {signal: abort.signal})
  }, [esptoolPath, flasherArgs, port, baudRate, abort])

  const progress = useObservable(observable, INITIAL_SPAWN_STATE)
  const {output, error, completed} = progress

  // An exit key while esptool writes asks first, then stops it and exits
  const [aborted, setAborted] = useState(false)
  const confirmAbort = useConfirmAbort(!completed && !aborted, () => {
    abort.abort()
    setAborted(true)
  })
  useEffect(() => {
    if (aborted) process.exit(130)
  }, [aborted])

  const success = completed && !error && !aborted
  const connect = useCallback(() => runPostFlash(port), [port])
  const lastLine = getLastLine(output)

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
        {success ? 'Flashed' : 'Flashing'} {flasherArgs.chip} firmware via {port}
        {error ? <Text> failed</Text> : null}
      </Text>
      <BoardSummary board={board} chosenImage={chosenImage} warnings={warnings} />
      {!completed && lastLine ? (
        <Box paddingLeft={2}>
          <Text color="gray">{lastLine}</Text>
        </Box>
      ) : null}
      {aborted ? (
        <Text color="yellow">{figures.warning} Flashing aborted.</Text>
      ) : confirmAbort && !completed ? (
        <AbortQuestion during="flash" />
      ) : null}
      {error ? (
        <Box flexDirection="column" paddingLeft={2}>
          {output.map((chunk, i) => (
            <Text key={i} color={chunk.type === 'err' ? 'red' : 'gray'}>
              {textDecoder.decode(chunk.output)}
            </Text>
          ))}
          <Text color="red">{spawnErrorMessage(error, 'esptool')}</Text>
        </Box>
      ) : null}
      <AfterFlash success={success} connect={connect} />
    </Box>
  )
}

type Uf2State =
  | {status: 'flashing'; message: string}
  | {status: 'done'; method: Uf2Method; before: {path: string; serialNumber?: string}[]}
  | {status: 'failed'; error: Error}

/** Write an RP2 image (flashUf2), then reconnect to the board on the serial
 *  port it comes back on. */
function Uf2Progress(props: {plan: Uf2Plan; warnings: string[]}) {
  const {plan, warnings} = props
  const abort = useMemo(() => new AbortController(), [])
  const [state, setState] = useState<Uf2State>({
    status: 'flashing',
    message: 'Looking for the board…',
  })

  useEffect(() => {
    let cancelled = false
    async function run() {
      // The ports before the flash, to find the one the board comes back on
      const before = await listPorts()
      const method = await flashUf2({
        uf2: plan.uf2,
        port: plan.port,
        signal: abort.signal,
        onProgress: (message) => {
          if (!cancelled) setState({status: 'flashing', message})
        },
      })
      if (!cancelled) setState({status: 'done', method, before})
    }
    run().catch((err: unknown) => {
      if (!cancelled) {
        setState({status: 'failed', error: err instanceof Error ? err : new Error(String(err))})
      }
    })
    return () => {
      cancelled = true
    }
  }, [plan, abort])

  const completed = state.status !== 'flashing'
  const [aborted, setAborted] = useState(false)
  const confirmAbort = useConfirmAbort(!completed && !aborted, () => {
    abort.abort()
    setAborted(true)
  })
  useEffect(() => {
    if (aborted) process.exit(130)
  }, [aborted])
  useEffect(() => {
    if (state.status === 'failed') process.exitCode = 1
  }, [state.status])

  const before = state.status === 'done' ? state.before : undefined
  const connect = useCallback(async () => {
    const serial = before?.find((p) => p.path === plan.port)?.serialNumber
    const port = await waitForBoardPort({serial, before: (before ?? []).map((p) => p.path)})
    if (port === undefined) throw new Error('it did not come back as a serial port')
    return runPostFlash(port)
  }, [before, plan.port])

  const what = plan.board?.name ?? plan.name ?? basename(plan.uf2)
  return (
    <Box flexDirection="column">
      <Text>
        {state.status === 'failed' ? (
          <Text color="red">{figures.cross}</Text>
        ) : state.status === 'done' ? (
          <Text color="green">{figures.tick}</Text>
        ) : (
          <Spinner spinner={spinners.dots} />
        )}{' '}
        {state.status === 'done'
          ? `Flashed ${what} ${state.method.via === 'picotool' ? 'with picotool' : `to ${state.method.drive}`}`
          : state.status === 'failed'
            ? `Flashing ${what} failed`
            : state.message}
      </Text>
      <BoardSummary board={plan.board} chosenImage={plan.chosenImage} warnings={warnings} />
      {aborted ? (
        <Text color="yellow">{figures.warning} Flashing aborted.</Text>
      ) : confirmAbort && !completed ? (
        <AbortQuestion during="flash" />
      ) : null}
      {state.status === 'failed' ? (
        <Box paddingLeft={2}>
          <Text color="red">{describeError(state.error)}</Text>
        </Box>
      ) : null}
      <AfterFlash success={state.status === 'done'} connect={connect} />
    </Box>
  )
}

function getLastLine(output: SpawnState['output']): string {
  for (let i = output.length - 1; i >= 0; i--) {
    const text = textDecoder.decode(output[i]!.output)
    // Split on either CR or LF so esptool's \r-overwritten progress
    // updates are treated as distinct lines, not concatenated.
    const lines = text.split(/[\r\n]+/)
    for (let j = lines.length - 1; j >= 0; j--) {
      const line = lines[j]!.trim()
      if (line) return line
    }
  }
  return ''
}

const textDecoder = new TextDecoder()
