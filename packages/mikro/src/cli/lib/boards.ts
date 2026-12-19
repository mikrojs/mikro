import {existsSync, readFileSync, statSync} from 'node:fs'
import * as fs from 'node:fs/promises'
import * as path from 'node:path'

import {chipFamily, chips, UF2_FILE} from '@mikrojs/firmware'
import {
  type BoardImage,
  type BoardProblem,
  type GenericBoard,
  type ImageInfo,
  loadBoards,
} from '@mikrojs/firmware/boards'
import {findPackageDir} from '@mikrojs/firmware/manifest'

import {bundledBoardsDir, bundledImages} from './bundledImages.ts'
import {assertNoLegacyMikroConfig} from './legacyConfig.ts'

export interface BoardInfo {
  /** The board's name, as its firmware reports it ("@acme/boards/t-display",
   *  "esp32c6-generic"). */
  name: string
  /** Target chip (e.g. "esp32s3") */
  chip: string
  description?: string
  /** The export that declares the board ("@acme/boards/t-display"). */
  specifier?: string
  /** The image folder: flasher_args.json and the files it lists. Absent for a
   *  bundled board whose image is missing (in the repository, where the
   *  release has not built them). */
  dir?: string
  /** One of the generic images that ship with mikro. */
  bundled?: boolean
  /** Where `mikro fw build` builds the board, when that folder exists (a
   *  workspace, or the board author's own checkout). */
  buildDir?: string
  /** The features of the full image, from its firmware.json. */
  features?: string[]
  /** The board's other images (`no-ble`), besides the full one. */
  images?: ImageInfo[]
  /** False when only the other images are built, so `dir` holds no image. */
  fullBuilt?: false
  /** For a board that runs a generic image: that generic board's name. Its
   *  images are the board's, flashed with the board's name written in. */
  firmware?: string
}

/** The suffix of a board's folders in `.mikro/`: none for the board at `.`,
 *  `-t-display` for `./t-display`, then `+no-ble` for one of its images. */
function boardSuffix(key: string, image?: string): string {
  return `${key === '.' ? '' : `-${key.replace(/^\.\//, '')}`}${image ? `+${image}` : ''}`
}

/** Where `mikro fw build` builds a board: `.mikro/build-fw` for the board at
 *  `.`, `.mikro/build-fw-t-display` for `./t-display`, and
 *  `.mikro/build-fw-t-display+no-ble` for one of its images. */
export function boardBuildDir(packageDir: string, key: string, image?: string): string {
  return path.join(packageDir, '.mikro', `build-fw${boardSuffix(key, image)}`)
}

/** The file an RP2 build writes the UF2 to, named after ports/rp2's `project()`. */
export const RP2_BUILT_UF2 = 'mikrojs_rp2.uf2'

/** The firmware project `mikro fw build` generates for a board or one of
 *  its images: `.mikro/fw`, `.mikro/fw-t-display`, `.mikro/fw-t-display+no-ble`. */
export function boardProjectDir(packageDir: string, key: string, image?: string): string {
  return path.join(packageDir, '.mikro', `fw${boardSuffix(key, image)}`)
}

function fromImage(image: BoardImage, bundled?: boolean): BoardInfo {
  const buildDir = bundled ? undefined : boardBuildDir(image.packageDir, image.key)
  return {
    name: image.name,
    chip: image.chip,
    description: image.description,
    specifier: image.specifier,
    dir: image.dir,
    ...(image.features ? {features: image.features} : {}),
    ...(image.images?.length ? {images: image.images} : {}),
    ...(image.fullBuilt === false ? {fullBuilt: false as const} : {}),
    ...(bundled ? {bundled} : {}),
    ...(buildDir !== undefined && existsSync(buildDir) ? {buildDir} : {}),
  }
}

/** The bundled generic board `image` flashed as the board `name`: its
 *  image, with the board's name written in. */
export function onGenericImage(
  image: BoardInfo,
  name: string,
  own: {description?: string; specifier?: string} = {},
): BoardInfo {
  return {
    name,
    chip: image.chip,
    description: own.description ?? image.description,
    ...(own.specifier !== undefined ? {specifier: own.specifier} : {}),
    firmware: image.name,
    ...(image.dir !== undefined ? {dir: image.dir} : {}),
    ...(image.features ? {features: image.features} : {}),
    ...(image.images?.length ? {images: image.images} : {}),
    ...(image.fullBuilt === false ? {fullBuilt: false as const} : {}),
  }
}

/** A board that runs a generic image, as that image with the board's name,
 *  or why it can't be flashed. */
function fromGeneric(
  board: GenericBoard,
  bundled: BoardInfo[],
): {ok: true; value: BoardInfo} | {ok: false; problem: BoardProblem} {
  const image = bundled.find((b) => b.name === board.firmware)
  if (image === undefined) {
    return {
      ok: false,
      problem: {
        specifier: board.specifier,
        message: `it runs ${board.firmware}, which is not a generic board this CLI has`,
      },
    }
  }
  return {ok: true, value: onGenericImage(image, board.name, board)}
}

/** The RP2 generic boards: an RP2 chip has one per board, as the Pico 2 W's
 *  image drives a radio on pins that are ordinary GPIOs on other boards. */
const RP2_GENERIC = [
  {name: 'pico2', chip: 'rp2350', description: 'Raspberry Pi Pico 2'},
  {name: 'pico2w', chip: 'rp2350', description: 'Raspberry Pi Pico 2 W'},
]

/** The generic boards: `<chip>-generic` for each ESP32 chip and the RP2
 *  boards, with the image mikro ships for each when it has one. */
export function bundledBoards(): BoardInfo[] {
  const {boards} = bundledImages()
  const generic = [
    ...chips.map((chip) => ({name: `${chip}-generic`, chip, description: `Generic ${chip} board`})),
    ...RP2_GENERIC,
  ]
  return generic.map((board) => {
    const image = boards.find((b) => b.name === board.name && b.chip === board.chip)
    return image ? fromImage(image, true) : {...board, bundled: true}
  })
}

interface PkgJson {
  dependencies?: Record<string, string>
  devDependencies?: Record<string, string>
  /** Legacy config namespace, renamed to `mikro`. Presence is an error. */
  mikrojs?: unknown
}

/**
 * The boards the project's dependencies declare: every export with a
 * `firmware` condition whose firmware.json parses, and the ones that don't (not
 * built, or not a Mikro.js image). The package with the bundled generic
 * boards (the app's mikro) is skipped: they are the fallback, not project
 * boards. So is @mikrojs/firmware, whose versions from before the generic
 * boards moved to mikro export them too.
 */
export async function discoverBoards(
  projectDir: string,
): Promise<{boards: BoardInfo[]; problems: BoardProblem[]}> {
  const boards: BoardInfo[] = []
  const problems: BoardProblem[] = []
  let pkg: PkgJson
  try {
    pkg = JSON.parse(await fs.readFile(path.join(projectDir, 'package.json'), 'utf8')) as PkgJson
  } catch {
    return {boards, problems}
  }
  assertNoLegacyMikroConfig(pkg, 'package.json')

  const bundled = path.resolve(bundledBoardsDir(projectDir))
  const generic = bundledBoards()
  const add = (loaded: ReturnType<typeof loadBoards>) => {
    boards.push(...loaded.boards.map((image) => fromImage(image)))
    for (const board of loaded.generic) {
      const found = fromGeneric(board, generic)
      if (found.ok) boards.push(found.value)
      else problems.push(found.problem)
    }
    problems.push(...loaded.problems)
  }
  // A board package's own boards, so it can flash them from its own folder
  if (path.resolve(projectDir) !== bundled) add(loadBoards(projectDir))
  for (const depName of Object.keys({...pkg.dependencies, ...pkg.devDependencies})) {
    if (depName === '@mikrojs/firmware') continue
    const depDir = findPackageDir(depName, projectDir)
    if (depDir === undefined || path.resolve(depDir) === bundled) continue
    add(loadBoards(depDir))
  }
  return {boards, problems}
}

/** The app binary an image flashes, from its flasher_args.json: named after
 *  the firmware project's `project()`, so not always `mikrojs.bin`. */
function appFile(imageDir: string): string | undefined {
  try {
    const {app} = JSON.parse(readFileSync(path.join(imageDir, 'flasher_args.json'), 'utf8')) as {
      app?: {file?: unknown}
    }
    return typeof app?.file === 'string' ? app.file : undefined
  } catch {
    return undefined
  }
}

/** Why a board's image is older than its last build, or undefined. Only a
 *  board whose build folder is on disk can have one. */
export function staleImage(board: BoardInfo): string | undefined {
  const {dir, buildDir} = board
  if (dir === undefined || buildDir === undefined) return undefined
  const rp2 = chipFamily(board.chip) === 'rp2'
  const app = rp2 ? UF2_FILE : appFile(dir)
  if (app === undefined) return undefined
  const built = path.join(buildDir, rp2 ? RP2_BUILT_UF2 : app)
  const image = path.join(dir, app)
  if (!existsSync(built) || !existsSync(image)) return undefined
  if (statSync(built).mtimeMs <= statSync(image).mtimeMs) return undefined
  return `the image of ${board.name} is older than its last build in ${buildDir}; run \`mikro fw build\` in its package`
}
