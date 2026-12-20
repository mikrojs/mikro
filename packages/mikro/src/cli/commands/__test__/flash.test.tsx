import {stripVTControlCharacters} from 'node:util'

import {cleanup, render} from 'ink-testing-library'
import {of} from 'rxjs'
import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import type {FlashPlan} from '../../lib/flashFirmware.ts'
import Flash from '../flash.tsx'

const PORT = '/dev/tty.fixture'

const {resolveFlashPlan, resolveUf2Plan, assertFilesystemKept, openSession, devices, drives} =
  vi.hoisted(() => ({
    resolveFlashPlan: vi.fn(),
    resolveUf2Plan: vi.fn(),
    assertFilesystemKept: vi.fn(),
    openSession: vi.fn(),
    devices: {value: [] as {path: string; vendorId?: string; productId?: string}[]},
    drives: {value: [] as string[]},
  }))

const ONE_DEVICE = [{path: '/dev/tty.fixture'}]
vi.mock('../../hooks/useDevices.ts', () => ({
  useDevices: () => ({status: 'success', value: devices.value}),
}))
vi.mock('../../lib/flashFirmware.ts', () => ({
  resolveFlashPlan,
  resolveUf2Plan,
  assertFilesystemKept,
}))
vi.mock('../../lib/uf2Flash.ts', async (importOriginal) => ({
  ...(await importOriginal<typeof import('../../lib/uf2Flash.ts')>()),
  findBootselDrives: async () => drives.value,
}))
// The device probe: a device running custom firmware.
vi.mock('../../lib/serial/openSession.ts', () => ({openSession}))
function customFirmwareDevice() {
  openSession.mockResolvedValue({
    session: {awaitReady$: () => of({fw: 'my-firmware', chip: 'esp32c6'})},
    close: () => {},
  })
}

// --force skips the device probe, so the flash plan is the only thing the
// prompt can wait for.
function screen() {
  return <Flash args={{port: PORT, force: true} as never} />
}

describe('mikro flash confirmation', () => {
  beforeEach(() => {
    devices.value = ONE_DEVICE
    drives.value = []
  })
  afterEach(() => {
    cleanup()
    vi.restoreAllMocks()
    resolveFlashPlan.mockReset()
    resolveUf2Plan.mockReset()
    assertFilesystemKept.mockReset()
    openSession.mockReset()
  })

  it('does not ask for a go-ahead while the flash plan is still resolving', async () => {
    resolveFlashPlan.mockReturnValue(new Promise<FlashPlan>(() => {}))

    const {lastFrame} = render(screen())
    await vi.waitFor(() => expect(resolveFlashPlan).toHaveBeenCalled())

    const frame = stripVTControlCharacters(lastFrame() ?? '')
    expect(frame).toContain('Preparing firmware…')
    expect(frame).not.toContain('Continue?')
  })

  it('refuses a plan that fails without having asked first', async () => {
    const exit = vi.spyOn(process, 'exit').mockImplementation(() => undefined as never)
    resolveFlashPlan.mockRejectedValue(new Error('esp32s3-generic is an esp32s3 board'))

    const {frames} = render(screen())
    await vi.waitFor(() => expect(exit).toHaveBeenCalledWith(1))

    const seen = frames.map((frame) => stripVTControlCharacters(frame))
    expect(seen.at(-1)).toContain('esp32s3-generic is an esp32s3 board')
    expect(seen.some((frame) => frame.includes('Continue?'))).toBe(false)
  })

  it("warns before the go-ahead when a board's image is older than its build", async () => {
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32s3'},
      image: 'board',
      board: {name: 'knob', source: 'flag'},
      warnings: ['the image of knob is older than the last build in /work/knob'],
    } as unknown as FlashPlan)

    const {lastFrame} = render(screen())

    await vi.waitFor(() => {
      const frame = stripVTControlCharacters(lastFrame() ?? '')
      expect(frame).toContain('the image of knob is older than the last build')
      expect(frame).toContain('Continue? (y/N)')
    })
  })

  it('asks once the plan has resolved', async () => {
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6'},
      image: 'bundled',
      warnings: [],
    } as unknown as FlashPlan)

    const {lastFrame} = render(screen())

    await vi.waitFor(() =>
      expect(stripVTControlCharacters(lastFrame() ?? '')).toContain('Continue? (y/N)'),
    )
  })

  it('refuses the bundled image over custom firmware without --force', async () => {
    const exit = vi.spyOn(process, 'exit').mockImplementation(() => undefined as never)
    customFirmwareDevice()
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6'},
      image: 'bundled',
      warnings: [],
    } as unknown as FlashPlan)

    const {lastFrame} = render(<Flash args={{port: PORT} as never} />)

    await vi.waitFor(() => expect(exit).toHaveBeenCalledWith(1))
    const frame = stripVTControlCharacters(lastFrame() ?? '').replaceAll(/\s+/g, ' ')
    expect(frame).toContain('Device is running custom firmware ("my-firmware")')
    // Also printed for `mikro fw build --flash`, which has --force but no --build-dir
    expect(frame).toContain('Re-run with --force')
    expect(frame).toContain('mikro flash --build-dir <your-firmware-build>')
  })

  it("warns before flashing a board's image over other firmware", async () => {
    customFirmwareDevice()
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6'},
      image: 'board',
      board: {name: '@acme/devboard', source: 'dependency'},
      warnings: [],
    } as unknown as FlashPlan)

    const {lastFrame} = render(<Flash args={{port: PORT} as never} />)

    await vi.waitFor(() => {
      const frame = stripVTControlCharacters(lastFrame() ?? '')
      expect(frame).toContain(
        'The device runs other firmware ("my-firmware"), which this replaces with',
      )
      expect(frame).toContain('Continue? (y/N)')
    })
  })

  it('checks the device before the plan, which may reset it', async () => {
    openSession.mockReturnValue(new Promise(() => {}))
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6'},
      image: 'bundled',
      warnings: [],
    } as unknown as FlashPlan)

    const {lastFrame} = render(<Flash args={{port: PORT} as never} />)

    await vi.waitFor(() => expect(openSession).toHaveBeenCalled())
    expect(stripVTControlCharacters(lastFrame() ?? '')).toContain('Checking device firmware…')
    expect(resolveFlashPlan).not.toHaveBeenCalled()
  })

  it('shows the app filesystem size the firmware will have', async () => {
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6', flashSize: '8MB'},
      image: 'bundled',
      warnings: [],
      filesystemSize: 0x570000,
    } as unknown as FlashPlan)

    const {lastFrame} = render(screen())

    await vi.waitFor(() =>
      expect(stripVTControlCharacters(lastFrame() ?? '')).toContain(
        'App filesystem: 5.4 MB (8MB flash)',
      ),
    )
  })

  it('refuses a shrinking app filesystem without having asked first', async () => {
    const exit = vi.spyOn(process, 'exit').mockImplementation(() => undefined as never)
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6'},
      image: 'from',
      warnings: [],
    } as unknown as FlashPlan)
    assertFilesystemKept.mockRejectedValue(new Error('This firmware shrinks the app filesystem'))

    // --from skips the firmware identity probe without --force, which would
    // also skip the filesystem check.
    const {frames} = render(
      <Flash args={{port: PORT, from: 'https://example.com/fw.tar.gz'} as never} />,
    )
    await vi.waitFor(() => expect(exit).toHaveBeenCalledWith(1))

    const seen = frames.map((frame) => stripVTControlCharacters(frame))
    expect(seen.at(-1)).toContain('This firmware shrinks the app filesystem')
    expect(seen.some((frame) => frame.includes('Continue?'))).toBe(false)
  })

  it('refuses the bundled RP2 image over custom firmware on that board', async () => {
    const exit = vi.spyOn(process, 'exit').mockImplementation(() => undefined as never)
    customFirmwareDevice()
    resolveFlashPlan.mockResolvedValue({
      kind: 'uf2',
      uf2: '/mikro/dist-fw/pico2w/full/mikrojs.uf2',
      image: 'bundled',
      board: {name: 'pico2w', source: 'flag'},
      warnings: [],
      port: PORT,
    } satisfies FlashPlan)

    const {lastFrame} = render(<Flash args={{port: PORT} as never} />)

    await vi.waitFor(() => expect(exit).toHaveBeenCalledWith(1))
    expect(stripVTControlCharacters(lastFrame() ?? '')).toContain(
      'Device is running custom firmware',
    )
  })

  it('probes the one RP2 port among several devices before an RP2 flash', async () => {
    const exit = vi.spyOn(process, 'exit').mockImplementation(() => undefined as never)
    const rp2 = '/dev/cu.usbmodem1'
    devices.value = [
      {path: '/dev/tty.esp', vendorId: '303a', productId: '1001'},
      {path: rp2, vendorId: '2e8a', productId: '0009'},
    ]
    openSession.mockResolvedValue({
      session: {awaitReady$: () => of({fw: 'my-firmware', chip: 'rp2350'})},
      close: () => {},
    })
    resolveUf2Plan.mockImplementation(async (opts: {port?: string}) => ({
      kind: 'uf2',
      uf2: '/mikro/dist-fw/pico2w/full/mikrojs.uf2',
      image: 'bundled',
      board: {name: 'pico2w', source: 'flag'},
      warnings: [],
      ...(opts.port === undefined ? {} : {port: opts.port}),
    }))

    const {lastFrame} = render(<Flash args={{board: 'pico2w'} as never} />)

    await vi.waitFor(() => expect(exit).toHaveBeenCalledWith(1))
    expect(openSession).toHaveBeenCalledWith(expect.objectContaining({port: rp2}))
    expect(resolveUf2Plan).toHaveBeenLastCalledWith(
      expect.objectContaining({port: rp2, deviceChip: 'rp2350', deviceFw: 'my-firmware'}),
    )
    expect(stripVTControlCharacters(lastFrame() ?? '')).toContain(
      'Device is running custom firmware',
    )
  })

  it('asks before a UF2 flash of a board in BOOTSEL mode, with no filesystem check', async () => {
    customFirmwareDevice()
    // The device on the port is not the board, so its firmware is not replaced
    resolveFlashPlan.mockResolvedValue({
      kind: 'uf2',
      uf2: '/mikro/dist-fw/pico2w/full/mikrojs.uf2',
      image: 'bundled',
      board: {name: 'pico2w', source: 'flag'},
      warnings: [],
    } satisfies FlashPlan)

    const {lastFrame} = render(<Flash args={{port: PORT} as never} />)

    await vi.waitFor(() => {
      const frame = stripVTControlCharacters(lastFrame() ?? '').replaceAll(/\s+/g, ' ')
      expect(frame).toContain('This will flash new firmware to the RP2350 board')
      expect(frame).toContain('Continue? (y/N)')
    })
    expect(assertFilesystemKept).not.toHaveBeenCalled()
  })

  it('skips the filesystem check with --force', async () => {
    resolveFlashPlan.mockResolvedValue({
      esptoolPath: '/fixture/esptool',
      flasherArgs: {chip: 'esp32c6'},
      image: 'bundled',
      warnings: [],
    } as unknown as FlashPlan)

    const {lastFrame} = render(screen())

    await vi.waitFor(() =>
      expect(stripVTControlCharacters(lastFrame() ?? '')).toContain('Continue? (y/N)'),
    )
    expect(assertFilesystemKept).not.toHaveBeenCalled()
  })

  it('offers the RP2 boards for a BOOTSEL drive and flashes the one picked', async () => {
    devices.value = []
    drives.value = ['/Volumes/RP2350']
    const boards = [
      {name: 'pico2', chip: 'rp2350', bundled: true, description: 'Raspberry Pi Pico 2'},
      {name: 'pico2w', chip: 'rp2350', bundled: true, description: 'Raspberry Pi Pico 2 W'},
    ]
    resolveUf2Plan.mockImplementation(async (opts: {board?: string}) =>
      opts.board === undefined
        ? {choose: boards, drive: drives.value[0]}
        : {
            kind: 'uf2',
            uf2: `/mikro/dist-fw/${opts.board}/full/mikrojs.uf2`,
            image: 'bundled',
            board: {name: opts.board, source: 'picked'},
            warnings: [],
          },
    )

    const {lastFrame, stdin} = render(<Flash args={{} as never} />)

    await vi.waitFor(() => {
      const frame = stripVTControlCharacters(lastFrame() ?? '')
      expect(frame).toContain('Which board is the RP2350 in BOOTSEL mode at /Volumes/RP2350?')
      expect(frame).toContain('pico2w (rp2350)  Raspberry Pi Pico 2 W')
    })
    expect(resolveUf2Plan).toHaveBeenCalledWith(
      expect.objectContaining({bootselDrives: ['/Volumes/RP2350']}),
    )
    stdin.write('\u001B[B') // down to pico2w
    await vi.waitFor(() => expect(lastFrame()).toMatch(/❯ .*pico2w/))
    stdin.write('\r')
    await vi.waitFor(() => {
      const frame = stripVTControlCharacters(lastFrame() ?? '').replaceAll(/\s+/g, ' ')
      expect(frame).toContain('This will flash new firmware to the RP2350 board')
      expect(frame).toContain('Continue? (y/N)')
    })
    expect(resolveUf2Plan).toHaveBeenLastCalledWith(
      expect.objectContaining({board: 'pico2w', boardSource: 'picked'}),
    )
  })

  it('names the BOOTSEL drive, not a missing device, when a headless run must name the board', async () => {
    const exit = vi.spyOn(process, 'exit').mockImplementation(() => undefined as never)
    devices.value = []
    drives.value = ['/Volumes/RP2350']
    resolveUf2Plan.mockRejectedValue(
      new Error('The RP2350 in BOOTSEL mode at /Volumes/RP2350 cannot say which board it is.'),
    )

    const {lastFrame} = render(<Flash args={{yes: true} as never} />)

    await vi.waitFor(() => expect(exit).toHaveBeenCalledWith(1))
    const frame = stripVTControlCharacters(lastFrame() ?? '')
    expect(frame).toContain('cannot say which board it is')
    expect(frame).not.toContain('No devices found')
    expect(resolveUf2Plan).toHaveBeenCalledWith(
      expect.objectContaining({bootselDrives: ['/Volumes/RP2350']}),
    )
  })
})
