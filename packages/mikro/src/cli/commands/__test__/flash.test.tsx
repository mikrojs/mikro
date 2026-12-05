import {stripVTControlCharacters} from 'node:util'

import {cleanup, render} from 'ink-testing-library'
import {of} from 'rxjs'
import {afterEach, describe, expect, it, vi} from 'vitest'

import type {FlashPlan} from '../../lib/flashFirmware.ts'
import Flash from '../flash.tsx'

const PORT = '/dev/tty.fixture'

const {resolveFlashPlan, assertFilesystemKept, openSession} = vi.hoisted(() => ({
  resolveFlashPlan: vi.fn(),
  assertFilesystemKept: vi.fn(),
  openSession: vi.fn(),
}))

vi.mock('../../hooks/useDevices.ts', () => ({
  useDevices: () => ({status: 'success', value: [{path: '/dev/tty.fixture'}]}),
}))
vi.mock('../../lib/flashFirmware.ts', () => ({resolveFlashPlan, assertFilesystemKept}))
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
  afterEach(() => {
    cleanup()
    vi.restoreAllMocks()
    resolveFlashPlan.mockReset()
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
})
