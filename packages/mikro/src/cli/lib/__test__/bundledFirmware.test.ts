import {describe, expect, it, vi} from 'vitest'

import {customFirmwareOf, genericBoardOf} from '../bundledFirmware.ts'

// A checkout that has built only the matter image of the bundled S3 board.
vi.mock('../boards.ts', () => ({
  bundledBoards: () => [
    {
      name: 'esp32s3-generic',
      chip: 'esp32s3',
      bundled: true,
      dir: '/mikro/dist-fw/esp32s3-generic/full',
      fullBuilt: false,
      images: [{name: 'matter', features: [], dir: '/mikro/dist-fw/esp32s3-generic/matter'}],
    },
    // Two boards for one chip
    {
      name: 'pico2',
      chip: 'rp2350',
      bundled: true,
      dir: '/mikro/dist-fw/pico2/full',
    },
    {name: 'pico2w', chip: 'rp2350', bundled: true, dir: '/mikro/dist-fw/pico2w/full'},
  ],
}))

describe('customFirmwareOf', () => {
  it('treats a device reporting no identity as the bundled firmware (legacy)', () => {
    expect(customFirmwareOf({chip: 'esp32c6'}, '@mikrojs/firmware-dev')).toBeUndefined()
  })

  it('treats an identity matching the bundled prebuilt as bundled', () => {
    expect(
      customFirmwareOf({fw: '@mikrojs/firmware-dev', chip: 'esp32c6'}, '@mikrojs/firmware-dev'),
    ).toBeUndefined()
  })

  it('returns the identity when it differs from the bundled name', () => {
    expect(customFirmwareOf({fw: 'acme-sensor-fw', chip: 'esp32c6'}, '@mikrojs/firmware-dev')).toBe(
      'acme-sensor-fw',
    )
  })

  it('counts an identity as custom when no bundled name is recorded', () => {
    expect(customFirmwareOf({fw: 'acme-sensor-fw', chip: 'esp32c6'}, undefined)).toBe(
      'acme-sensor-fw',
    )
  })

  it('counts an identity as custom when the chip is unknown', () => {
    // Default bundledName path: no chip means no prebuilt lookup, so no match.
    expect(customFirmwareOf({fw: 'acme-sensor-fw', chip: null})).toBe('acme-sensor-fw')
  })

  it('matches the bundled board when only its other images are built', () => {
    expect(customFirmwareOf({fw: 'esp32s3-generic', chip: 'esp32s3'})).toBeUndefined()
  })

  it('matches each of the bundled boards for a chip by name', () => {
    expect(customFirmwareOf({fw: 'pico2', chip: 'rp2350'})).toBeUndefined()
    expect(customFirmwareOf({fw: 'pico2w', chip: 'rp2350'})).toBeUndefined()
    expect(customFirmwareOf({fw: '@mikrojs/firmware-rp2-dev', chip: 'rp2350'})).toBe(
      '@mikrojs/firmware-rp2-dev',
    )
    // A bundled board's name with another chip is not that board
    expect(customFirmwareOf({fw: 'pico2w', chip: 'esp32s3'})).toBe('pico2w')
  })
})

describe('genericBoardOf', () => {
  const generic = {fw: 'esp32c6-generic', chip: 'esp32c6'}

  it('is the board a device on the generic firmware was flashed as', () => {
    expect(genericBoardOf({...generic, board: '@acme/boards/xiao'}, 'esp32c6-generic')).toEqual({
      name: '@acme/boards/xiao',
      firmware: 'esp32c6-generic',
    })
  })

  it('is undefined for the plain generic firmware, a board image and legacy firmware', () => {
    expect(
      genericBoardOf({...generic, board: 'esp32c6-generic'}, 'esp32c6-generic'),
    ).toBeUndefined()
    expect(
      genericBoardOf({fw: '@acme/knob', board: '@acme/knob', chip: 'esp32s3'}, 'esp32s3-generic'),
    ).toBeUndefined()
    expect(
      genericBoardOf({board: 'esp32c6-generic', chip: 'esp32c6'}, 'esp32c6-generic'),
    ).toBeUndefined()
  })

  it("finds the board when only the generic firmware's other images are built", () => {
    expect(
      genericBoardOf({fw: 'esp32s3-generic', board: '@acme/boards/xiao', chip: 'esp32s3'}),
    ).toEqual({name: '@acme/boards/xiao', firmware: 'esp32s3-generic'})
  })
})
