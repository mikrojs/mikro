#!/usr/bin/env node
/* eslint-disable no-console */
// Set up the RP2 port (`pn setup:rp2`): check out its submodules, then report
// which tools are missing and how to install them. Installs nothing itself.
import {spawnSync} from 'node:child_process'
import {existsSync, readdirSync, readFileSync} from 'node:fs'
import {homedir} from 'node:os'
import {dirname, join} from 'node:path'
import {fileURLToPath} from 'node:url'

const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..')

function git(...args: string[]): void {
  const {status, error} = spawnSync('git', args, {cwd: repoRoot, stdio: 'inherit'})
  if (error) console.error('git could not be run:', error)
  if (status !== 0) process.exit(1)
}

function isOnPath(command: string): boolean {
  return spawnSync(command, ['--version'], {stdio: 'ignore'}).error === undefined
}

// `update = none` in .gitmodules keeps other builds from fetching these;
// --checkout overrides it. FreeRTOS keeps its RP2350 port in a nested submodule.
git('submodule', 'update', '--init', '--checkout', '--depth', '1', 'ports/rp2/deps')
const kernel = 'ports/rp2/deps/FreeRTOS-Kernel'
const kernelPorts = 'portable/ThirdParty/Community-Supported-Ports'
git('-C', kernel, 'submodule', 'update', '--init', '--depth', '1', kernelPorts)

const SDK_LIBS = ['lib/tinyusb', 'lib/cyw43-driver', 'lib/lwip', 'lib/mbedtls']

/** What is wrong with the Pico SDK at `sdk`, and how to fix it. */
function sdkProblems(sdk: string): string[] {
  const fetchLibs = `  git -C "${sdk}" submodule update --init --depth 1 ${SDK_LIBS.join(' ')}`
  const versionFile = join(sdk, 'pico_sdk_version.cmake')
  if (!existsSync(versionFile)) {
    return [
      `Pico SDK not found at ${sdk}. Set PICO_SDK_PATH if it is elsewhere, or get it with:\n` +
        `  git clone --depth 1 --branch 2.2.0 https://github.com/raspberrypi/pico-sdk "${sdk}"\n` +
        fetchLibs,
    ]
  }
  const problems: string[] = []
  const source = readFileSync(versionFile, 'utf8')
  const major = /^\s*set\(PICO_SDK_VERSION_MAJOR (\d+)\)/m.exec(source)?.[1]
  const minor = /^\s*set\(PICO_SDK_VERSION_MINOR (\d+)\)/m.exec(source)?.[1]
  const known = major !== undefined && minor !== undefined
  if (!known || Number(major) < 2 || (major === '2' && Number(minor) < 2)) {
    const version = known ? `version ${major}.${minor}` : 'an unknown version'
    problems.push(
      `The Pico SDK at ${sdk} is ${version}. The port needs 2.2.0 or later: ` +
        'update it, or set PICO_SDK_PATH to a newer checkout.',
    )
  }
  if (SDK_LIBS.some((lib) => !existsSync(join(sdk, lib)) || !readdirSync(join(sdk, lib)).length)) {
    problems.push(`The Pico SDK at ${sdk} is missing submodules. Fetch them with:\n${fetchLibs}`)
  }
  return problems
}

// The default is the one in ports/rp2/.envrc.
const sdkPath = process.env.PICO_SDK_PATH || join(homedir(), 'pico-sdk')
const problems = sdkProblems(sdkPath)

if (!process.env.PICO_TOOLCHAIN_PATH && !isOnPath('arm-none-eabi-gcc')) {
  problems.push(
    process.platform === 'darwin'
      ? 'The Arm GNU toolchain is not installed. Install it with:\n' +
          '  brew install --cask gcc-arm-embedded'
      : // Ubuntu's GCC 14 package has a newlib whose inttypes.h lacks PRId64.
        "The Arm GNU toolchain is not on PATH. Install Arm's own build (Ubuntu's package does not work):\n" +
          '  https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads',
  )
}

for (const problem of problems) console.log(`\n${problem}`)

if (!isOnPath('picotool')) {
  const install =
    process.platform === 'darwin'
      ? 'Install it with:\n  brew install picotool'
      : 'Get it from:\n  https://github.com/raspberrypi/picotool'
  console.log(`\nOptional: picotool is not installed. \`mikro erase\` needs it. ${install}`)
}
if (!process.env.PICO_SDK_PATH) {
  console.log(
    '\nPICO_SDK_PATH is not set in this shell, and the build needs it. direnv sets it in ports/rp2; elsewhere, run:\n' +
      `  export PICO_SDK_PATH="${sdkPath}"`,
  )
}

if (problems.length > 0) {
  console.log('\nRun this again when the above is in place.')
  process.exit(1)
}
console.log(
  '\nThe submodules, the Pico SDK and the toolchain are in place. See ports/rp2/README.md.',
)
