import pkg from 'mikro/package.json' with {type: 'json'}
import {afterEach, beforeEach, describe, expect, it, vi} from 'vitest'

import {
  checkFirmwareCompat,
  customFirmwareFix,
  formatAdvisory,
  formatBestEffortWarning,
  formatCustomIncompatibleError,
  formatIncompatibleError,
} from '../firmwareCompat.ts'

const cliVersion = pkg.version

// no `mikro` on the PATH, so the hints name the package manager
beforeEach(() => {
  vi.stubEnv('PATH', '')
})
afterEach(() => {
  vi.unstubAllEnvs()
})

describe('checkFirmwareCompat', () => {
  it('returns "match" when device matches the CLI version exactly', () => {
    const result = checkFirmwareCompat(cliVersion)
    expect(result.status).to.equal('match')
    expect(result.direction).to.be.null
    expect(result.deviceVersion).to.equal(cliVersion)
    expect(result.cliVersion).to.equal(cliVersion)
  })

  it('returns "match" when CLI and device are the same prerelease build', () => {
    // Regression: a prerelease sorts below its own breakage floor
    // (0.14.0-pr-229.x < 0.14.0), so the range check alone would flag a
    // device running the exact CLI version as incompatible.
    const prerelease = '0.14.0-pr-229.g0d8db1b'
    const result = checkFirmwareCompat(prerelease, prerelease)
    expect(result.status).to.equal('match')
  })

  it('returns "match" when the versions differ only in +sha build metadata', () => {
    // Firmware bakes the unstripped package.json version into sys.version,
    // while npm strips build metadata at publish — the same release reaches
    // us under both spellings.
    const device = '0.15.0-pr-300.20260613094217+abc1234'
    const cli = '0.15.0-pr-300.20260613094217'
    expect(checkFirmwareCompat(device, cli).status).to.equal('match')
    expect(checkFirmwareCompat(cli, device).status).to.equal('match')
  })

  it('returns "incompatible" when device reports no version', () => {
    const result = checkFirmwareCompat(null)
    expect(result.status).to.equal('incompatible')
    expect(result.deviceVersion).to.be.null
  })

  it('returns "incompatible" for a wildly higher major version', () => {
    const result = checkFirmwareCompat('99.0.0')
    expect(result.status).to.equal('incompatible')
  })

  it('accepts a prerelease device version that falls within the CLI range', () => {
    // Build a prerelease at the same major.minor as the CLI so the only thing
    // that could exclude it is semver's default prerelease handling.
    const [maj, min] = cliVersion.split('.')
    const prerelease = `${maj}.${min}.99-pr-14.20260427170853+abc1234`
    const result = checkFirmwareCompat(prerelease)
    expect(result.status).to.not.equal('incompatible')
  })

  it('exposes a required range derived from the CLI version', () => {
    const result = checkFirmwareCompat(cliVersion)
    expect(result.requiredRange).to.match(/^\^/)
  })
})

describe('formatAdvisory', () => {
  it('formats the device-older message', () => {
    const result = checkFirmwareCompat(cliVersion)
    // Force a synthetic update_available result to test formatting independent of CLI version.
    const synthetic = {
      ...result,
      status: 'update_available' as const,
      direction: 'device_older' as const,
      deviceVersion: '1.0.0',
      cliVersion: '1.2.0',
    }
    const msg = formatAdvisory(synthetic, 'pnpm')
    expect(msg).to.contain('device is running mikrojs v1.0.0')
    expect(msg).to.contain('your project uses v1.2.0')
    expect(msg).to.contain('pnpm mikro flash')
  })

  it('formats the device-newer message', () => {
    const result = checkFirmwareCompat(cliVersion)
    const synthetic = {
      ...result,
      status: 'update_available' as const,
      direction: 'device_newer' as const,
      deviceVersion: '1.2.0',
      cliVersion: '1.0.0',
    }
    const msg = formatAdvisory(synthetic, 'pnpm')
    expect(msg).to.contain('your project uses mikrojs v1.0.0')
    expect(msg).to.contain('device is running v1.2.0')
    expect(msg).to.contain('pnpm add mikro@latest')
  })

  it('renders pm-specific commands', () => {
    const synthetic = {
      status: 'update_available' as const,
      direction: 'device_older' as const,
      deviceVersion: '1.0.0',
      cliVersion: '1.2.0',
      requiredRange: '^1.0.0',
    }
    expect(formatAdvisory(synthetic, 'npm')).to.contain('npx mikro flash')
    expect(formatAdvisory(synthetic, 'pnpm')).to.contain('pnpm mikro flash')
    expect(formatAdvisory(synthetic, 'yarn')).to.contain('yarn mikro flash')
    expect(formatAdvisory(synthetic, 'bun')).to.contain('bunx mikro flash')
  })
})

describe('formatIncompatibleError', () => {
  it('formats a message with the pm-specific update command', () => {
    const result = checkFirmwareCompat('99.0.0')
    const msg = formatIncompatibleError(result, 'pnpm')
    expect(msg).to.contain('v99.0.0')
    expect(msg).to.contain('pnpm mikro flash')
  })

  it('handles missing device version', () => {
    const result = checkFirmwareCompat(null)
    const msg = formatIncompatibleError(result, 'npm')
    expect(msg).to.contain('vunknown')
    expect(msg).to.contain('npx mikro flash')
  })
})

describe('formatCustomIncompatibleError', () => {
  it('names the custom firmware and advises rebuilding instead of the stock flash', () => {
    const result = checkFirmwareCompat('99.0.0')
    const msg = formatCustomIncompatibleError(result, 'acme-sensor-fw', 'pnpm')
    expect(msg).to.contain('v99.0.0')
    expect(msg).to.contain('"acme-sensor-fw"')
    expect(msg).to.contain('pnpm mikro idf build flash')
    expect(msg).to.contain('pnpm mikro flash --build-dir')
    expect(msg).to.contain('pnpm mikro flash --force')
    expect(msg).not.to.contain('to update device')
  })

  it('advises a UF2 build and mikro flash for an RP2 board, not ESP-IDF', () => {
    const result = checkFirmwareCompat('99.0.0')
    const msg = formatCustomIncompatibleError(result, 'acme-pico-fw', 'pnpm', 'rp2350')
    expect(msg).to.contain('pnpm mikro flash --build-dir <build folder or .uf2>')
    expect(msg).not.to.contain('idf build flash')
    expect(formatCustomIncompatibleError(result, 'acme', 'pnpm', 'esp32c6')).to.contain(
      'pnpm mikro idf build flash',
    )
  })
})

describe('customFirmwareFix', () => {
  it('names the build to flash for the chip family', () => {
    expect(customFirmwareFix('rp2350')).not.to.contain('idf')
    expect(customFirmwareFix('rp2350')).to.contain('mikro flash --build-dir <build folder or .uf2>')
    expect(customFirmwareFix('esp32c6')).to.contain('mikro idf build flash')
    expect(customFirmwareFix(undefined)).to.contain('mikro idf build flash')
  })
})

describe('formatBestEffortWarning', () => {
  it('suggests installing a matching CLI version when the device reported one', () => {
    const result = checkFirmwareCompat('0.5.0')
    const msg = formatBestEffortWarning(result, 'pnpm')
    expect(msg).to.contain('v0.5.0')
    expect(msg).to.contain('Attempting anyway')
    expect(msg).to.contain('pnpm add mikro@0.5.0')
    expect(msg).to.contain('pnpm mikro flash')
  })

  it('only suggests reflashing when the device reported no version', () => {
    const result = checkFirmwareCompat(null)
    const msg = formatBestEffortWarning(result, 'npm')
    expect(msg).to.contain('did not report a version')
    expect(msg).to.contain('npx mikro flash')
    expect(msg).to.not.contain('mikro@')
  })
})
